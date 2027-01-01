// SPDX-License-Identifier: Apache-2.0
// ESP8266 RTOS SDK uses tcpip_adapter, not ESP32's esp_netif station handles.
#include <stdio.h>
#include <string.h>
#include "esp_openclaw_node_wifi.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_timer.h"
#include "tcpip_adapter.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "sodium.h"

#define TAG "oc_sta"
#define ONLINE BIT0
#define WANTED BIT1
static EventGroupHandle_t events;
static SemaphoreHandle_t control;
static esp_timer_handle_t retry;
static uint8_t last_reason;

static void schedule_retry(void)
{
    if (xEventGroupGetBits(events) & WANTED) {
        // An already armed retry need not be rescheduled.
        (void)esp_timer_start_once(retry, 3000000);
    }
}

static esp_err_t start_station_link(void)
{
    xEventGroupSetBits(events, WANTED);
    esp_err_t err = esp_wifi_connect();
    if (err != ESP_OK) schedule_retry();
    return err;
}

static void retry_connect(void *arg)
{
    (void)arg;
    if (xSemaphoreTake(control, 0) != pdTRUE) {
        schedule_retry();
        return;
    }
    if ((xEventGroupGetBits(events) & (ONLINE | WANTED)) == WANTED &&
        esp_wifi_connect() != ESP_OK) {
        schedule_retry();
    }
    xSemaphoreGive(control);
}

static void handle_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        last_reason = ((const wifi_event_sta_disconnected_t *)data)->reason;
        xEventGroupClearBits(events, ONLINE);
        schedule_retry();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP &&
               (xEventGroupGetBits(events) & WANTED)) {
        last_reason = 0;
        xEventGroupSetBits(events, ONLINE);
        puts("OC wifi online");
    }
}

esp_err_t esp_openclaw_node_wifi_start(void)
{
    events = xEventGroupCreate();
    control = xSemaphoreCreateMutex();
    if (!events || !control) return ESP_ERR_NO_MEM;
    esp_timer_create_args_t t = { .callback = retry_connect, .name = "sta_retry" };
    ESP_RETURN_ON_ERROR(esp_timer_create(&t, &retry), TAG, "retry timer");
    tcpip_adapter_init();
    ESP_RETURN_ON_ERROR(esp_event_loop_create_default(), TAG, "event loop");
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&init), TAG, "Wi-Fi init");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED,
                        handle_event, NULL), TAG, "station events");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                        handle_event, NULL), TAG, "IP events");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_FLASH), TAG, "Wi-Fi storage");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_STA), TAG, "station only");
    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "Wi-Fi start");
    ESP_RETURN_ON_ERROR(esp_wifi_set_ps(WIFI_PS_NONE), TAG, "power save");
    wifi_config_t config = {0};
    esp_err_t err = esp_wifi_get_config(WIFI_IF_STA, &config);
    bool saved = config.sta.ssid[0] != 0;
    sodium_memzero(&config, sizeof(config));
    if (err == ESP_OK && saved) (void)start_station_link();
    return err;
}

bool esp_openclaw_node_wifi_wait_for_connection(TickType_t timeout)
{
    return (xEventGroupWaitBits(events, ONLINE, pdFALSE, pdTRUE, timeout) & ONLINE) != 0;
}

bool esp_openclaw_node_wifi_is_connected(void)
{
    return (xEventGroupGetBits(events) & ONLINE) != 0;
}

static void stop_station_link(void)
{
    xEventGroupClearBits(events, WANTED | ONLINE);
    (void)esp_timer_stop(retry);
    (void)esp_wifi_disconnect();
}

static esp_err_t configure(const char *ssid, const char *password)
{
    size_t n = strlen(ssid), m = password ? strlen(password) : 0;
    wifi_config_t cfg = {0};
    if (n > sizeof(cfg.sta.ssid) || m > sizeof(cfg.sta.password) ||
        (m && m < 8)) return ESP_ERR_INVALID_ARG;
    memcpy(cfg.sta.ssid, ssid, n);
    if (m) {
        memcpy(cfg.sta.password, password, m);
        cfg.sta.threshold.authmode = WIFI_AUTH_WPA2_PSK;
    }
    xSemaphoreTake(control, portMAX_DELAY);
    // A refused write must not drop the current association or its retry timer.
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &cfg);
    sodium_memzero(&cfg, sizeof(cfg));
    if (err == ESP_OK) {
        stop_station_link();
        if (n) (void)start_station_link();
    }
    xSemaphoreGive(control);
    return err;
}

esp_err_t esp_openclaw_node_wifi_set_credentials(const char *ssid, const char *pass)
{
    return ssid && *ssid ? configure(ssid, pass) : ESP_ERR_INVALID_ARG;
}

esp_err_t esp_openclaw_node_wifi_clear_credentials(void)
{
    return configure("", NULL);
}

esp_err_t esp_openclaw_node_wifi_disconnect(void)
{
    xSemaphoreTake(control, portMAX_DELAY);
    stop_station_link();
    xSemaphoreGive(control);
    return ESP_OK;
}

esp_err_t esp_openclaw_node_wifi_connect(void)
{
    xSemaphoreTake(control, portMAX_DELAY);
    wifi_config_t cfg = {0};
    esp_err_t err = esp_wifi_get_config(WIFI_IF_STA, &cfg);
    if (err == ESP_OK && !cfg.sta.ssid[0]) err = ESP_ERR_NOT_FOUND;
    sodium_memzero(&cfg, sizeof(cfg));
    if (err == ESP_OK && !esp_openclaw_node_wifi_is_connected()) {
        err = start_station_link();
    }
    xSemaphoreGive(control);
    return err;
}

esp_err_t esp_openclaw_node_wifi_scan(wifi_ap_record_t *ap, uint16_t *count, uint16_t *total)
{
    if (!ap || !count || !total || !*count) return ESP_ERR_INVALID_ARG;
    xSemaphoreTake(control, portMAX_DELAY);
    esp_err_t err = ESP_ERR_WIFI_STATE;
    if (!(xEventGroupGetBits(events) & (WANTED | ONLINE))) {
        err = esp_wifi_scan_start(NULL, true);
        if (err == ESP_OK) {
            err = esp_wifi_scan_get_ap_num(total);
            esp_err_t read = esp_wifi_scan_get_ap_records(count, ap);
            if (err == ESP_OK) err = read;
        }
    }
    xSemaphoreGive(control);
    return err;
}

void esp_openclaw_node_wifi_get_status(esp_openclaw_node_wifi_status_t *out)
{
    *out = (esp_openclaw_node_wifi_status_t){0};
    wifi_config_t cfg = {0};
    if (esp_wifi_get_config(WIFI_IF_STA, &cfg) == ESP_OK) {
        memcpy(out->ssid, cfg.sta.ssid, sizeof(cfg.sta.ssid));
        out->has_saved_network = out->ssid[0] != 0;
    }
    sodium_memzero(&cfg, sizeof(cfg));
    out->last_disconnect_reason = last_reason;
    if (!esp_openclaw_node_wifi_is_connected()) return;
    tcpip_adapter_ip_info_t ip;
    if (tcpip_adapter_get_ip_info(TCPIP_ADAPTER_IF_STA, &ip) != ESP_OK || !ip.ip.addr) return;
    out->connected = true;
    snprintf(out->ip, sizeof(out->ip), IPSTR, IP2STR(&ip.ip));
    snprintf(out->netmask, sizeof(out->netmask), IPSTR, IP2STR(&ip.netmask));
    snprintf(out->gateway, sizeof(out->gateway), IPSTR, IP2STR(&ip.gw));
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
        out->ap_info_valid = true;
        out->rssi = ap.rssi;
        out->channel = ap.primary;
        out->authmode = ap.authmode;
    }
}
