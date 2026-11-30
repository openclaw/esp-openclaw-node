#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
typedef int esp_openclaw_node_internal_state_t;
enum { ESP_OK, ESP_FAIL, ESP_ERR_NO_MEM,
    ESP_OPENCLAW_NODE_INTERNAL_IDLE, ESP_OPENCLAW_NODE_INTERNAL_CONNECTING,
    ESP_OPENCLAW_NODE_INTERNAL_READY, ESP_OPENCLAW_NODE_INTERNAL_DESTROYING,
    ESP_OPENCLAW_NODE_INTERNAL_CLOSED,
    ESP_OPENCLAW_NODE_WORK_MSG_REQUEST_CONNECT, ESP_OPENCLAW_NODE_WORK_MSG_REQUEST_DISCONNECT,
    ESP_OPENCLAW_NODE_WORK_MSG_REQUEST_GATEWAY, ESP_OPENCLAW_NODE_WORK_MSG_WS_CONNECTED,
    ESP_OPENCLAW_NODE_WORK_MSG_WS_DISCONNECTED, ESP_OPENCLAW_NODE_WORK_MSG_WS_ERROR,
    ESP_OPENCLAW_NODE_WORK_MSG_WS_FATAL, ESP_OPENCLAW_NODE_WORK_MSG_DATA, ESP_OPENCLAW_NODE_WORK_MSG_SHUTDOWN,
    ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST, ESP_OPENCLAW_NODE_CONNECT_FAILURE_CONNECTION_LOST };
typedef struct { int type; uint32_t transport_id; esp_err_t local_err; char *text; } esp_openclaw_node_work_message_t;
typedef struct node {
    int state;
    uint32_t active_transport_id, fatal_transport_id, disconnected_transport_id;
    esp_err_t fatal_transport_err, disconnected_transport_err;
    bool transport_connected, client_started;
    void *work_queue;
} *esp_openclaw_node_handle_t;
#define pdTRUE 1
#define ESP_OPENCLAW_NODE_TASK_POLL_TICKS 250
#define ESP_OPENCLAW_NODE_TAG "test"
/* Evaluate logged expressions so production variables stay checked by -Werror. */
#define ESP_LOGW(tag, ...) do { (void)(tag); if (false) printf(__VA_ARGS__); } while (0)
#define ESP_LOGE ESP_LOGW

static esp_openclaw_node_work_message_t queue[4];
static unsigned queued, data_count, terminal_count, terminal_at_data_count;
static bool locked, inject_busy;
static esp_openclaw_node_handle_t replace_during_enqueue;
static esp_err_t terminal_error;
static void esp_openclaw_node_lock_state(esp_openclaw_node_handle_t n) { (void)n; assert(!locked); locked = true; }
static void esp_openclaw_node_unlock_state(esp_openclaw_node_handle_t n) { (void)n; assert(locked); locked = false; }
static bool esp_openclaw_node_should_accept_callback_transport_id_locked(esp_openclaw_node_handle_t n, uint32_t id)
{ assert(locked); return id != 0 && id == n->active_transport_id && n->state != ESP_OPENCLAW_NODE_INTERNAL_DESTROYING && n->state != ESP_OPENCLAW_NODE_INTERNAL_CLOSED; }
static void esp_openclaw_node_free_work_message_payload(esp_openclaw_node_work_message_t *m) { free(m->text); m->text = NULL; }
static int xQueueSend(void *q, const esp_openclaw_node_work_message_t *m, int wait)
{ assert(q && !locked && wait == 0); if (queued == 4) { if (replace_during_enqueue) replace_during_enqueue->active_transport_id = 8; return 0; } queue[queued++] = *m; return pdTRUE; }
static void esp_openclaw_node_clear_session_wait_state_locked(esp_openclaw_node_handle_t n) { (void)n; assert(locked); }
#include "production_0.inc"

static bool esp_openclaw_node_state_is_connecting(int state) { return state == ESP_OPENCLAW_NODE_INTERNAL_CONNECTING; }
static const char *esp_openclaw_node_internal_state_name(int state) { (void)state; return "synthetic"; }
static const char *esp_err_to_name(int err) { (void)err; return "synthetic"; }
static void terminal(esp_openclaw_node_handle_t n, int err)
{ assert(!locked); terminal_count++; terminal_error = err; terminal_at_data_count = data_count; n->state = ESP_OPENCLAW_NODE_INTERNAL_IDLE; n->active_transport_id = 0; n->transport_connected = false; n->client_started = false; }
static void esp_openclaw_node_complete_disconnected(esp_openclaw_node_handle_t n, int reason, int err, bool stop)
{ (void)stop; assert(reason == ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST); terminal(n, err); }
static void esp_openclaw_node_complete_connect_failed(esp_openclaw_node_handle_t n, int reason, int err, const char *detail, bool stop)
{ (void)stop; assert(reason == ESP_OPENCLAW_NODE_CONNECT_FAILURE_CONNECTION_LOST && detail == NULL); terminal(n, err); }
#include "production_1.inc"

static void emit_disconnect(esp_openclaw_node_handle_t n, uint32_t id, int err)
{
    esp_openclaw_node_work_message_t m = {.type = ESP_OPENCLAW_NODE_WORK_MSG_WS_DISCONNECTED, .transport_id = id, .local_err = err};
    esp_openclaw_node_enqueue_work_message_from_callback(n, &m);
}
static void fill_queue(esp_openclaw_node_handle_t n)
{
    while (queued < 4) {
        esp_openclaw_node_work_message_t m = {.type = ESP_OPENCLAW_NODE_WORK_MSG_DATA, .transport_id = n->active_transport_id, .text = strdup("data")};
        assert(m.text && xQueueSend(n->work_queue, &m, 0) == pdTRUE);
    }
}
static void esp_openclaw_node_process_gateway_message(esp_openclaw_node_handle_t n, const char *text)
{
    assert(text && !locked); data_count++;
    if (inject_busy && data_count == 1) { fill_queue(n); emit_disconnect(n, n->active_transport_id, 37); }
    if (inject_busy && data_count < 100) fill_queue(n);
}
static bool esp_openclaw_node_cancel_active_connect_if_requested(esp_openclaw_node_handle_t n) { (void)n; return false; }
static void esp_openclaw_node_fail_if_connect_timed_out(esp_openclaw_node_handle_t n) { (void)n; }
static void handle_request_connect(esp_openclaw_node_handle_t n, esp_openclaw_node_work_message_t *m) { (void)n; (void)m; assert(false); }
static void handle_request_disconnect(esp_openclaw_node_handle_t n) { (void)n; assert(false); }
static void handle_request_gateway(esp_openclaw_node_handle_t n, esp_openclaw_node_work_message_t *m) { (void)n; (void)m; assert(false); }
static void handle_ws_connected(esp_openclaw_node_handle_t n, const esp_openclaw_node_work_message_t *m) { (void)n; (void)m; assert(false); }
static void handle_shutdown_request(esp_openclaw_node_handle_t n) { (void)n; }
static void exit_node_task(esp_openclaw_node_handle_t n) { (void)n; assert(!locked); }
static int xQueueReceive(void *q, esp_openclaw_node_work_message_t *m, int wait)
{
    assert(q && !locked); (void)wait;
    if (!queued) { m->type = ESP_OPENCLAW_NODE_WORK_MSG_SHUTDOWN; return pdTRUE; }
    *m = queue[0]; memmove(queue, queue + 1, --queued * sizeof(queue[0])); return pdTRUE;
}
#include "production_2.inc"

int main(int argc, char **argv)
{
    assert(argc == 2);
    const char *scenario = argv[1];
    struct node n = {.state = ESP_OPENCLAW_NODE_INTERNAL_READY, .active_transport_id = 7, .work_queue = queue, .transport_connected = true, .client_started = true};
    if (!strcmp(scenario, "full-connecting")) n.state = ESP_OPENCLAW_NODE_INTERNAL_CONNECTING;
    if (!strcmp(scenario, "destroying")) n.state = ESP_OPENCLAW_NODE_INTERNAL_DESTROYING;
    if (!strcmp(scenario, "closed")) n.state = ESP_OPENCLAW_NODE_INTERNAL_CLOSED;
    inject_busy = !strcmp(scenario, "busy");
    fill_queue(&n);
    if (!strcmp(scenario, "replaced-during-enqueue")) replace_during_enqueue = &n;
    if (!strcmp(scenario, "normal")) { free(queue[--queued].text); free(queue[--queued].text); }
    if (!inject_busy) {
        emit_disconnect(&n, !strcmp(scenario, "stale") ? 6 : 7, 37);
        if (strcmp(scenario, "stale")) emit_disconnect(&n, 7, 41); /* CLOSED must not overwrite the first retained error. */
    }
    if (!strcmp(scenario, "replaced")) n.active_transport_id = 8;
    if (!strcmp(scenario, "fatal-and-disconnect")) { n.fatal_transport_id = 7; n.fatal_transport_err = ESP_ERR_NO_MEM; }
    esp_openclaw_node_task(&n);
    bool ignored = !strcmp(scenario, "stale") || !strcmp(scenario, "replaced") || !strcmp(scenario, "replaced-during-enqueue") || !strcmp(scenario, "destroying") || !strcmp(scenario, "closed");
    assert(terminal_count == (ignored ? 0 : 1));
    if (!ignored) {
        assert(n.state == ESP_OPENCLAW_NODE_INTERNAL_IDLE && n.active_transport_id == 0);
        assert(terminal_error == (!strcmp(scenario, "fatal-and-disconnect") ? ESP_ERR_NO_MEM : 37));
        assert(!n.transport_connected && !n.client_started);
        emit_disconnect(&n, 7, 99); assert(queued == 0); /* Old callbacks cannot affect a reconnect. */
    }
    if (inject_busy) assert(terminal_at_data_count == 1);
    if (!strcmp(scenario, "full-ready")) {
        n.state = ESP_OPENCLAW_NODE_INTERNAL_READY; n.active_transport_id = 8;
        n.transport_connected = n.client_started = true;
        emit_disconnect(&n, 8, 42); esp_openclaw_node_task(&n);
        assert(terminal_count == 2 && terminal_error == 42 && n.state == ESP_OPENCLAW_NODE_INTERNAL_IDLE);
    }
    printf("%s: terminal notifications=%u, data before terminal=%u\n", scenario, terminal_count, terminal_at_data_count);
    return 0;
}
