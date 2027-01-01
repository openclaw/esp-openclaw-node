// SPDX-License-Identifier: Apache-2.0
// Adapted from examples/esp32-node/main/app_main.c. No display or operator session.
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/uart.h"
#include "esp_console.h"
#include "esp_app_desc.h"
#include "esp_openclaw_node_example_cmd.h"
#include "esp_openclaw_node_example_repl_cmd.h"
#include "esp_openclaw_node_example_saved_session_reconnect.h"
#include "esp_openclaw_node_wifi.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "sodium.h"

static esp_openclaw_node_handle_t node;
static esp_openclaw_node_example_saved_session_reconnect_t reconnect;
static char input[ESP_OPENCLAW_NODE_BOOTSTRAP_CODE_MAX_LENGTH + 64];

static void node_event(esp_openclaw_node_handle_t handle, esp_openclaw_node_event_t event,
                       const void *details, void *ctx)
{
    (void)handle;
    esp_openclaw_node_example_saved_session_reconnect_handle_event(ctx, event, details);
    if (event == ESP_OPENCLAW_NODE_EVENT_CONNECTED) {
        printf("OC connected heap=%u\n", (unsigned)esp_get_free_heap_size());
    } else if (event == ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED) {
        const esp_openclaw_node_connect_failed_event_t *failure = details;
        printf("OC failed reason=%d error=%s\n", failure ? (int)failure->reason : -1,
               failure ? esp_err_to_name(failure->local_err) : "unknown");
    } else if (event == ESP_OPENCLAW_NODE_EVENT_DISCONNECTED) {
        puts("OC disconnected");
    }
}

static void report(void)
{
    printf("OC status id=%s connected=%u saved=%u wifi=%u heap=%u min=%u uptime=%u\n",
           esp_openclaw_node_get_device_id(node),
           esp_openclaw_node_get_connection_id(node) != 0,
           esp_openclaw_node_has_saved_session(node), esp_openclaw_node_wifi_is_connected(),
           (unsigned)esp_get_free_heap_size(), (unsigned)esp_get_minimum_free_heap_size(),
           (unsigned)(esp_timer_get_time() / 1000000));
}

// The SDK's stock console_run leaves tokens in a second private line buffer.
// Keep the exact stock handlers and parser but tokenize our wipeable input.
static esp_console_cmd_t commands[4];
static size_t command_count;

esp_err_t oc_console_register(const esp_console_cmd_t *cmd)
{
    if (!cmd || !cmd->command || !cmd->func) return ESP_ERR_INVALID_ARG;
    if (command_count >= sizeof(commands) / sizeof(commands[0])) return ESP_ERR_NO_MEM;
    commands[command_count++] = *cmd;
    return ESP_OK;
}

static bool run_input(void)
{
    char *argv[8];
    size_t argc = esp_console_split_argv(input, argv, sizeof(argv) / sizeof(argv[0]));
    if (!argc) return false;
    for (size_t i = 0; i < command_count; ++i) {
        if (strcmp(argv[0], commands[i].command) != 0) continue;
        if (commands[i].func((int)argc, argv) != 0) return false;
        if (!strcmp(argv[0], "status")) report();
        return true;
    }
    return false;
}

static void console_loop(void)
{
    // Keep the stock command grammar, but no local echo or line history.
    size_t used = 0;
    bool discard = false;
    uint8_t byte;
    for (;;) {
        if (uart_read_bytes(UART_NUM_0, &byte, 1, pdMS_TO_TICKS(500)) != 1) continue;
        if (byte == '\n' || byte == '\r') {
            if (discard) {
                puts("OC rejected input");
            } else if (used) {
                input[used] = 0;
                puts(run_input() ? "OC ok" : "OC rejected");
                fflush(stdout);
            }
            sodium_memzero(input, sizeof(input));
            discard = false;
            used = 0;
        } else if (byte < ' ' || byte == 0x7f || used + 1 >= sizeof(input)) {
            discard = true;
        } else if (!discard) {
            input[used++] = byte;
        }
    }
}

static esp_err_t check_storage(void)
{
    // Fail closed on damaged storage: never auto-erase or rotate an existing identity.
    esp_err_t err = nvs_flash_init();
    if (err != ESP_OK) return err;
    nvs_handle_t h;
    err = nvs_open("openclaw", NVS_READONLY, &h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    size_t len = 0;
    err = nvs_get_blob(h, "device_seed", NULL, &len);
    nvs_close(h);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err == ESP_OK && len != 32) return ESP_ERR_INVALID_SIZE;
    return err;
}

void app_main(void)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("OC ESP8266 stock %s reset=%d\n", esp_app_get_description()->version, esp_reset_reason());
    esp_err_t err = check_storage();
    if (err != ESP_OK) {
        printf("OC storage unavailable: %s; not erasing\n", esp_err_to_name(err));
        return;
    }
    ESP_ERROR_CHECK(esp_openclaw_node_wifi_start());
    esp_openclaw_node_config_t config;
    esp_openclaw_node_config_init_default(&config);
    config.display_name = "OpenClaw ESP8266";
    config.platform = "esp8266";
    config.device_family = "ESP8266";
    config.model_identifier = "esp8266";
    config.event_cb = node_event;
    config.event_user_ctx = &reconnect;
    config.use_cert_bundle = false;
    ESP_ERROR_CHECK(esp_openclaw_node_create(&config, &node));
    ESP_ERROR_CHECK(esp_openclaw_node_example_register_node_commands(node));
    ESP_ERROR_CHECK(esp_openclaw_node_example_saved_session_reconnect_start(
        &reconnect, node, "oc_reconnect"));
    ESP_ERROR_CHECK(esp_openclaw_node_example_repl_register_commands(node));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 1536, 0, 0, NULL, 0));
    report();
    puts("OC ready");
    console_loop();
}
