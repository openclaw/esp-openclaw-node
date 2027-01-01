// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include "esp_event.h"
#include "esp_transport_ws.h"
#include "freertos/FreeRTOS.h"

typedef struct oc_ws *esp_websocket_client_handle_t;
typedef enum {
    WEBSOCKET_EVENT_ANY = -1, WEBSOCKET_EVENT_ERROR, WEBSOCKET_EVENT_CONNECTED,
    WEBSOCKET_EVENT_DISCONNECTED, WEBSOCKET_EVENT_DATA, WEBSOCKET_EVENT_CLOSED
} esp_websocket_event_id_t;
typedef struct {
    const char *uri, *cert_pem, *cert_common_name;
    size_t cert_len;
    void *user_context;
    bool disable_auto_reconnect, keep_alive_enable, skip_cert_common_name_check;
    int network_timeout_ms, ping_interval_sec, pingpong_timeout_sec;
    int keep_alive_idle, keep_alive_interval, keep_alive_count;
    int task_prio, task_stack, buffer_size;
} esp_websocket_client_config_t;
typedef struct {
    const char *data_ptr;
    int data_len, payload_len, payload_offset;
    uint8_t op_code;
    bool fin;
    struct { esp_err_t esp_tls_last_esp_err; int esp_transport_sock_errno; } error_handle;
} esp_websocket_event_data_t;

esp_websocket_client_handle_t esp_websocket_client_init(const esp_websocket_client_config_t *);
esp_err_t esp_websocket_register_events(esp_websocket_client_handle_t, esp_websocket_event_id_t,
                                        esp_event_handler_t, void *);
esp_err_t esp_websocket_client_start(esp_websocket_client_handle_t);
esp_err_t esp_websocket_client_stop(esp_websocket_client_handle_t);
esp_err_t esp_websocket_client_destroy(esp_websocket_client_handle_t);
int esp_websocket_client_send_text(esp_websocket_client_handle_t, const char *, int, TickType_t);
int esp_websocket_client_send_with_opcode(esp_websocket_client_handle_t, ws_transport_opcodes_t,
                                           const uint8_t *, int, TickType_t);
