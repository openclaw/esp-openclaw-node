// SPDX-License-Identifier: Apache-2.0
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_openclaw_node_example_repl_cmd.h"
#include "esp_openclaw_node_wifi.h"
#include "esp_console.h"

static esp_console_cmd_t commands[4];
static size_t count;
static int calls;

esp_err_t esp_console_cmd_register(const esp_console_cmd_t *cmd)
{
    assert(count < sizeof(commands) / sizeof(commands[0]));
    commands[count++] = *cmd;
    return ESP_OK;
}

void esp_restart(void) { ++calls; }
const char *esp_err_to_name(esp_err_t err) { (void)err; return "error"; }
bool esp_openclaw_node_wifi_is_connected(void) { ++calls; return true; }
bool esp_openclaw_node_wifi_wait_for_connection(TickType_t ticks) { (void)ticks; ++calls; return true; }
void esp_openclaw_node_wifi_get_status(esp_openclaw_node_wifi_status_t *s) { (void)s; ++calls; }
esp_err_t esp_openclaw_node_wifi_clear_credentials(void) { ++calls; return ESP_OK; }
esp_err_t esp_openclaw_node_wifi_connect(void) { ++calls; return ESP_OK; }
esp_err_t esp_openclaw_node_wifi_disconnect(void) { ++calls; return ESP_OK; }
esp_err_t esp_openclaw_node_wifi_scan(wifi_ap_record_t *aps, uint16_t *n, uint16_t *total)
{
    (void)aps; (void)n; (void)total; ++calls; return ESP_OK;
}
esp_err_t esp_openclaw_node_wifi_set_credentials(const char *ssid, const char *password)
{
    (void)ssid; (void)password; ++calls; return ESP_OK;
}
bool esp_openclaw_node_has_saved_session(esp_openclaw_node_handle_t node)
{
    (void)node; ++calls; return true;
}
esp_err_t esp_openclaw_node_request_connect(esp_openclaw_node_handle_t node,
                                           const esp_openclaw_node_connect_request_t *request)
{
    (void)node; (void)request; ++calls; return ESP_OK;
}
esp_err_t esp_openclaw_node_request_disconnect(esp_openclaw_node_handle_t node)
{
    (void)node; ++calls; return ESP_OK;
}

static void check(int expected, int operations, char **args)
{
    int argc = 0;
    while (args[argc]) ++argc;
    for (size_t i = 0; i < count; ++i) {
        if (strcmp(commands[i].command, args[0]) != 0) continue;
        calls = 0;
        int result = commands[i].func(argc, args);
        if (result != expected || calls != operations) {
            fprintf(stderr, "%s %s: result %d, operations %d\n", args[0], argc > 1 ? args[1] : "", result, calls);
            exit(1);
        }
        return;
    }
    assert(false);
}

#define CHECK(result, operations, ...) check(result, operations, (char *[]){__VA_ARGS__, NULL})

int main(void)
{
    assert(esp_openclaw_node_example_repl_register_commands((void *)commands) == ESP_OK);
    CHECK(0, 0, "reboot", "--help");
    CHECK(0, 0, "status", "--help");
    CHECK(0, 0, "wifi", "--help");
    CHECK(0, 0, "gateway", "--help");
    char *wifi[] = {"set", "scan", "clear", "connect", "disconnect", NULL};
    char *gateway[] = {"token", "password", "no-auth", "setup-code", "connect", "disconnect", NULL};
    for (int i = 0; wifi[i]; ++i) CHECK(0, 0, "wifi", wifi[i], "--help");
    for (int i = 0; gateway[i]; ++i) CHECK(0, 0, "gateway", gateway[i], "--help");
    CHECK(0, 0, "gateway", "password", "wss://gateway.test", "--help");
    CHECK(0, 0, "gateway", "token", "wss://gateway.test", "--help");
    CHECK(0, 0, "gateway", "token", "--help", "fixture");
    CHECK(0, 0, "wifi", "set", "name", "--help");
    CHECK(0, 0, "wifi", "set", "--help", "fixture");
    CHECK(1, 0, "reboot", "unexpected");
    CHECK(1, 0, "wifi", "set");
    CHECK(1, 0, "wifi", "set", "name", "passphrase", "extra");
    CHECK(1, 0, "gateway", "no-auth");
    for (int i = 0; i < 2; ++i) {
        char *blank = i ? " \t " : "";
        CHECK(1, 0, "wifi", "set", blank);
        CHECK(1, 0, "gateway", "no-auth", blank);
        CHECK(1, 0, "gateway", "setup-code", blank);
        CHECK(1, 0, "gateway", "token", blank, "fixture");
        CHECK(1, 0, "gateway", "password", blank, "fixture");
    }
    CHECK(0, 1, "wifi", "set", "open network");
    CHECK(0, 1, "wifi", "set", "fixture", "passphrase");
    CHECK(0, 2, "gateway", "connect");
    CHECK(0, 2, "gateway", "no-auth", "ws://gateway.test");
    CHECK(0, 1, "reboot");
    return 0;
}
