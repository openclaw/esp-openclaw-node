// SPDX-License-Identifier: Apache-2.0
// SDK stand-ins for the real station adapter. Association is synchronous here.
#pragma once
typedef struct {
    struct {
        uint8_t ssid[32], password[64];
        struct { int authmode; } threshold;
    } sta;
} wifi_config_t;
typedef struct { uint8_t reason; } wifi_event_sta_disconnected_t;
typedef struct { struct { uint32_t addr; } ip, netmask, gw; } tcpip_adapter_ip_info_t;
typedef struct { void (*callback)(void *); const char *name; } esp_timer_create_args_t;
typedef void *esp_timer_handle_t;
typedef int wifi_init_config_t;

static const char WIFI_EVENT[] = "wifi", IP_EVENT[] = "ip";
enum { WIFI_EVENT_STA_DISCONNECTED, IP_EVENT_STA_GOT_IP, WIFI_IF_STA, TCPIP_ADAPTER_IF_STA };
#define WIFI_INIT_CONFIG_DEFAULT() 0
#define IPSTR "%u.%u.%u.%u"
#define IP2STR(ip) 10u, 23u, 0u, (unsigned)(ip)->addr
#define tcpip_adapter_init() ((void)0)
#define esp_event_loop_create_default() ESP_OK
#define esp_wifi_init(cfg) ((void)(cfg), ESP_OK)
#define esp_wifi_set_storage(...) ESP_OK
#define esp_wifi_set_mode(...) ESP_OK
#define esp_wifi_set_ps(...) ESP_OK
#define esp_wifi_start() ESP_OK
#define esp_timer_create(args, timer) ((void)(args), *(timer) = NULL, ESP_OK)
#define esp_timer_start_once(...) ESP_OK
#define esp_timer_stop(...) ESP_OK
#define esp_wifi_scan_start(...) ESP_ERR_NOT_SUPPORTED
#define esp_wifi_scan_get_ap_num(...) ESP_ERR_NOT_SUPPORTED
#define esp_wifi_scan_get_ap_records(...) ESP_ERR_NOT_SUPPORTED

static wifi_config_t saved = { .sta.ssid = "simulated" };
static esp_event_handler_t handlers[2];

static int esp_event_handler_register(esp_event_base_t base, int id, esp_event_handler_t fn, void *arg)
{
    handlers[id] = fn;
    return ESP_OK;
}

static int esp_wifi_get_config(int station, wifi_config_t *config)
{
    *config = saved;
    return ESP_OK;
}

static int esp_wifi_set_config(int station, const wifi_config_t *config)
{
    if (access("fixture-reject-wifi", F_OK) == 0) return ESP_FAIL;
    saved = *config;
    return ESP_OK;
}

static int esp_wifi_connect(void)
{
    assert(saved.sta.ssid[0]);
    handlers[IP_EVENT_STA_GOT_IP](NULL, IP_EVENT, IP_EVENT_STA_GOT_IP, NULL);
    return ESP_OK;
}

static int esp_wifi_disconnect(void)
{
    wifi_event_sta_disconnected_t event = { .reason = 1 };
    handlers[WIFI_EVENT_STA_DISCONNECTED](NULL, WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &event);
    return ESP_OK;
}

static int tcpip_adapter_get_ip_info(int station, tcpip_adapter_ip_info_t *info)
{
    *info = (tcpip_adapter_ip_info_t){ .ip.addr = 2, .gw.addr = 1 };
    return ESP_OK;
}

static int esp_wifi_sta_get_ap_info(wifi_ap_record_t *ap)
{
    *ap = (wifi_ap_record_t){ .rssi = -55, .primary = 1, .authmode = WIFI_AUTH_WPA2_PSK };
    return ESP_OK;
}
