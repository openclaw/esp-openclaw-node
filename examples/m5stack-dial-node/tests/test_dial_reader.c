#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_openclaw_reader.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_timer.h"

static size_t append_fixture(char *buffer, size_t capacity, size_t used, const char *format, ...)
{
    assert(used < capacity);
    va_list args;
    va_start(args, format);
    int written = vsnprintf(buffer + used, capacity - used, format, args);
    va_end(args);
    assert(written >= 0 && (size_t)written < capacity - used);
    return used + (size_t)written;
}

static unsigned device_timeouts;
static size_t json_allocated, json_peak, json_alloc_calls, json_fail_after = SIZE_MAX;
typedef union { max_align_t alignment; size_t bytes; } json_allocation_t;
static void *limited_json_malloc(size_t bytes)
{
    if (json_alloc_calls++ >= json_fail_after || bytes > 8192 - json_allocated) return NULL;
    json_allocation_t *block = malloc(sizeof(*block) + bytes);
    if (block == NULL) return NULL;
    block->bytes = bytes;
    json_allocated += bytes;
    if (json_allocated > json_peak) json_peak = json_allocated;
    return block + 1;
}
static void limited_json_free(void *value)
{
    if (value == NULL) return;
    json_allocation_t *block = (json_allocation_t *)value - 1;
    json_allocated -= block->bytes;
    free(block);
}
void test_log_warning(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    if (strcmp(format, "devices_response_diag stage=%d result=%d bytes=%u") == 0) {
        va_list inspect;
        va_copy(inspect, args);
        if (va_arg(inspect, int) == 8) ++device_timeouts;
        va_end(inspect);
    }
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}

struct esp_openclaw_node { uint32_t id; const char *uri; };
static struct esp_openclaw_node node = {0, "ws://gateway-a.example"};
static struct esp_openclaw_node client = {0, "ws://gateway-a.example"};
static esp_openclaw_node_event_cb_t event_cb;
static esp_openclaw_node_gateway_event_cb_t gateway_event_cb;
static esp_openclaw_node_gateway_request_cb_t chat_response;
static void *chat_context;
static unsigned random_sequence;
void esp_fill_random(void *buffer, size_t length) { memset(buffer, ++random_sequence, length); }
static void (*worker)(void *);
static jmp_buf idle;
static int waits, locked, creates, connects, disconnects, destroys, scopes, delays;
static unsigned snapshot_caps;
static bool expect_snapshot_caps;
static int fail_snapshot_cap = -1;
static esp_err_t create_result = ESP_OK, connect_result = ESP_ERR_NOT_FOUND, disconnect_result = ESP_OK;
static bool disconnect_during_delay, in_callback;
static esp_openclaw_node_handle_t fail_uri;
static int64_t now;
static int queries;
static char last_method[32], last_params[1024];
static esp_err_t query_result = ESP_OK;
static esp_openclaw_node_gateway_request_cb_t response;
static void *response_context;
static esp_openclaw_node_gateway_request_cb_t devices_response;
static void *devices_context;
static esp_openclaw_node_gateway_request_cb_t approval_response;
static void *approval_context;
static int write_scopes;
static bool registered_write;
static bool saved_session_present;
static bool cancel_restore_during_connect;
bool esp_openclaw_node_has_saved_session(esp_openclaw_node_handle_t handle) {
    assert(handle == &client && !locked); return saved_session_present;
}
static esp_openclaw_node_connect_source_t last_source;
static bool lease_held;
static unsigned bootstrap_calls, bootstrap_cancels;
static esp_openclaw_node_connect_attempt_t bootstrap_attempt;
static esp_openclaw_node_connect_authorize_t bootstrap_authorize;
static void *bootstrap_context;
esp_err_t esp_openclaw_node_validate_bootstrap_code(const char *code, const char *uri) {
    return strcmp(code, "test-bootstrap") == 0 && strcmp(uri, node.uri) == 0 ? ESP_OK : ESP_ERR_INVALID_ARG;
}
esp_err_t esp_openclaw_node_connect_lease_acquire(esp_openclaw_node_handle_t handle, esp_openclaw_node_connect_lease_t *lease) {
    assert(handle == &client && !lease_held && !locked); lease_held = true; *lease = 1; return ESP_OK;
}
esp_err_t esp_openclaw_node_connect_lease_release(esp_openclaw_node_handle_t handle, esp_openclaw_node_connect_lease_t lease) {
    assert(handle == &client && lease == 1 && lease_held && !locked);
    assert(bootstrap_attempt.state == ESP_OPENCLAW_NODE_CONNECT_ATTEMPT_SUCCEEDED ||
           bootstrap_attempt.state == ESP_OPENCLAW_NODE_CONNECT_ATTEMPT_FAILED);
    lease_held = false; return ESP_OK;
}
esp_err_t esp_openclaw_node_connect_begin_authorized(esp_openclaw_node_handle_t handle,
    esp_openclaw_node_connect_lease_t lease, const esp_openclaw_node_connect_request_t *request,
    esp_openclaw_node_connect_authorize_t authorize, void *context, esp_openclaw_node_connect_attempt_id_t *attempt) {
    assert(handle == &client && lease == 1 && lease_held && !locked && !registered_write);
    assert(request->source == ESP_OPENCLAW_NODE_CONNECT_SOURCE_SETUP_CODE && request->gateway_uri == NULL);
    assert(strcmp(request->value, "test-bootstrap") == 0 && authorize(context));
    bootstrap_authorize = authorize; bootstrap_context = context;
    bootstrap_attempt = (esp_openclaw_node_connect_attempt_t){.id = ++bootstrap_calls,
        .state = ESP_OPENCLAW_NODE_CONNECT_ATTEMPT_CONNECTING};
    *attempt = bootstrap_attempt.id; return ESP_OK;
}
esp_err_t esp_openclaw_node_connect_snapshot(esp_openclaw_node_handle_t handle,
    esp_openclaw_node_connect_lease_t lease, esp_openclaw_node_connect_attempt_id_t attempt,
    esp_openclaw_node_connect_attempt_t *snapshot) {
    assert(handle == &client && lease == 1 && lease_held && attempt == bootstrap_attempt.id && !locked);
    *snapshot = bootstrap_attempt; return ESP_OK;
}
esp_err_t esp_openclaw_node_connect_cancel(esp_openclaw_node_handle_t handle,
    esp_openclaw_node_connect_lease_t lease, esp_openclaw_node_connect_attempt_id_t attempt) {
    assert(handle == &client && lease == 1 && lease_held && attempt == bootstrap_attempt.id && !locked);
    assert(!bootstrap_authorize(bootstrap_context)); ++bootstrap_cancels;
    bootstrap_attempt.state = ESP_OPENCLAW_NODE_CONNECT_ATTEMPT_FAILED;
    esp_openclaw_node_connect_failed_event_t failure = {.reason = ESP_OPENCLAW_NODE_CONNECT_FAILURE_CANCELED};
    event_cb(&client, ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED, &failure, NULL);
    return ESP_OK;
}
static struct fake_timer { void (*callback)(void *); void *arg; int64_t deadline; } timers[2];
static unsigned timer_count;
int64_t esp_timer_get_time(void) { return now; }
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *out) {
    assert(timer_count < 2); struct fake_timer *timer = &timers[timer_count++];
    timer->callback = args->callback; timer->arg = args->arg;
    *out = timer; return ESP_OK;
}
esp_err_t esp_timer_start_once(esp_timer_handle_t handle, uint64_t delay) {
    assert(handle >= timers && handle < timers + 2); handle->deadline = now + delay; return ESP_OK;
}
esp_err_t esp_timer_stop(esp_timer_handle_t handle) {
    assert(handle >= timers && handle < timers + 2); handle->deadline = 0; return ESP_OK;
}
esp_err_t esp_openclaw_node_gateway_request_on_connection(esp_openclaw_node_handle_t handle,
    uint32_t connection, const char *method, const char *params,
    esp_openclaw_node_gateway_request_cb_t callback, void *context) {
    bool chat = strcmp(method, "chat.history") == 0 || strcmp(method, "chat.send") == 0;
    assert((chat || strcmp(method, "sessions.create") == 0 || !locked) && !in_callback && handle == &client && connection == client.id);
    assert(strlen(method) < sizeof(last_method) && strlen(params) < sizeof(last_params));
    strcpy(last_method, method);
    strcpy(last_params, params);
    assert(strcmp(method, "agents.list") != 0 || strcmp(params, "{}") == 0);
    ++queries;
    if (query_result == ESP_OK) {
        if (chat) {
            assert(chat_response == NULL); chat_response = callback; chat_context = context;
        } else if (strcmp(method, "node.list") == 0) {
            assert(devices_response == NULL && strcmp(params, "{}") == 0);
            devices_response = callback; devices_context = context;
        } else if (strncmp(method, "device.scopes.", 14) == 0) {
            assert(approval_response == NULL); approval_response = callback; approval_context = context;
        } else { assert(response == NULL); response = callback; response_context = context; }
    }
    return query_result;
}

SemaphoreHandle_t xSemaphoreCreateMutex(void) {
    static bool reader_created;
    if (!reader_created) { reader_created = true; return &locked; }
    return calloc(1, sizeof(int));
}
void xSemaphoreTake(SemaphoreHandle_t sem, uint32_t ticks) {
    assert(sem != NULL && ticks == portMAX_DELAY && !*(int *)sem && !in_callback);
    *(int *)sem = 1;
}
void xSemaphoreGive(SemaphoreHandle_t sem) { assert(sem != NULL && *(int *)sem); *(int *)sem = 0; }
void vSemaphoreDelete(SemaphoreHandle_t sem) { assert(sem != NULL && !*(int *)sem); if (sem != &locked) free(sem); }
int xTaskCreate(void (*fn)(void *), const char *name, uint32_t stack, void *arg, int priority, TaskHandle_t *out) {
    (void)name; (void)arg; (void)priority; assert(stack >= 4096);
    worker = fn; *out = &worker; return pdPASS;
}
uint32_t ulTaskNotifyTake(int clear, uint32_t ticks) {
    assert(clear == pdTRUE && ticks == 1000 && !locked);
    if (waits++) longjmp(idle, 1);
    return 1;
}
void xTaskNotifyGive(TaskHandle_t task) { assert(task == &worker); }
void vTaskDelay(uint32_t ticks) {
    assert(ticks == 1000 && !locked); ++delays;
    if (disconnect_during_delay) {
        disconnect_during_delay = false;
        node.id = 0;
        esp_openclaw_reader_node_event(ESP_OPENCLAW_NODE_EVENT_DISCONNECTED);
    }
}
void esp_openclaw_node_config_init_default(esp_openclaw_node_config_t *config) { memset(config, 0, sizeof(*config)); }
esp_err_t esp_openclaw_node_create(const esp_openclaw_node_config_t *config, esp_openclaw_node_handle_t *out) {
    assert(!locked && strcmp(config->role, "operator") == 0 && config->event_cb != NULL);
    assert(strcmp(config->display_name, "Test Reader") == 0);
    assert(strcmp(config->model_identifier, "test-board") == 0);
    assert(strcmp(config->tls_common_name, "gateway.example") == 0);
    assert(config->compact_gateway_responses == expect_snapshot_caps);
    ++creates;
    if (create_result != ESP_OK) { esp_err_t err = create_result; create_result = ESP_OK; return err; }
    snapshot_caps = 0;
    event_cb = config->event_cb; gateway_event_cb = config->gateway_event_cb; *out = &client; return ESP_OK;
}
esp_err_t esp_openclaw_node_register_capability(esp_openclaw_node_handle_t handle, const char *cap) {
    assert(handle == &client && client.id == 0 && expect_snapshot_caps);
    const char *const expected[] = {"health-summary", "hello-health-on-demand", "hello-presence-self", "chat-only-assistant-text"};
    unsigned index = 0;
    while (index < 4 && strcmp(cap, expected[index]) != 0) ++index;
    assert(index < 4 && !(snapshot_caps & (1U << index)));
    if ((int)index == fail_snapshot_cap) return ESP_ERR_NO_MEM;
    snapshot_caps |= 1U << index;
    return ESP_OK;
}
esp_err_t esp_openclaw_node_register_scope(esp_openclaw_node_handle_t handle, const char *scope) {
    assert(handle == &client && client.id == 0);
    if (strcmp(scope, "operator.write") == 0) { ++write_scopes; registered_write = true; }
    else { assert(strcmp(scope, "operator.read") == 0); ++scopes; }
    return ESP_OK;
}
esp_err_t esp_openclaw_node_destroy(esp_openclaw_node_handle_t handle) {
    assert(handle == &client); registered_write = false; ++destroys; return ESP_OK;
}
esp_err_t esp_openclaw_node_request_connect(esp_openclaw_node_handle_t handle, const esp_openclaw_node_connect_request_t *request) {
    assert(!locked && handle == &client);
    assert(snapshot_caps == (expect_snapshot_caps ? 15U : 0U));
    last_source = request->source;
    if (request->source == ESP_OPENCLAW_NODE_CONNECT_SOURCE_DEVICE_TOKEN) {
        assert(registered_write && strcmp(request->gateway_uri, node.uri) == 0);
        assert(strcmp(request->value, "test-approved-token") == 0);
    } else {
        assert(request->source == ESP_OPENCLAW_NODE_CONNECT_SOURCE_SAVED_SESSION);
        assert(request->gateway_uri == NULL && request->value == NULL);
    }
    ++connects;
    if (cancel_restore_during_connect) {
        cancel_restore_during_connect = false;
        esp_openclaw_reader_messaging_snapshot_t snapshot;
        esp_openclaw_reader_messaging_copy(&snapshot);
        assert(snapshot.state == ESP_OPENCLAW_READER_MESSAGING_CONNECTING);
        assert(esp_openclaw_reader_messaging_cancel(snapshot.revision) == ESP_OK);
    }
    return connect_result;
}
esp_err_t esp_openclaw_node_request_disconnect(esp_openclaw_node_handle_t handle) {
    assert(!locked && handle == &client); ++disconnects; return disconnect_result;
}
uint32_t esp_openclaw_node_get_connection_id(esp_openclaw_node_handle_t handle) { assert(!in_callback); return handle != NULL ? handle->id : 0; }
char *esp_openclaw_node_dup_gateway_uri(esp_openclaw_node_handle_t handle) { assert(!in_callback); if (handle == fail_uri) { fail_uri = NULL; return NULL; } return strdup(handle->uri); }

static void step(void) { waits = 0; if (!setjmp(idle)) worker(NULL); assert(!locked); }
static void status(const char *expected, bool ready) {
    cJSON *result = esp_openclaw_reader_status();
    assert(result != NULL);
    assert(strcmp(cJSON_GetObjectItem(result, "state")->valuestring, expected) == 0);
    assert(cJSON_IsTrue(cJSON_GetObjectItem(result, "readConnected")) == ready);
    cJSON_Delete(result);
}
static void agent_status(esp_openclaw_reader_state_t expected, size_t count) {
    esp_openclaw_reader_agents_t snapshot;
    esp_openclaw_reader_agents_copy(&snapshot);
    assert(snapshot.state == expected && snapshot.page.count == count);
}
static void respond(const char *json) {
    assert(response != NULL);
    esp_openclaw_node_gateway_result_t result = {.ok = json != NULL, .payload_json = json};
    locked = 1; in_callback = true;
    response(&client, &result, response_context);
    in_callback = false; locked = 0; response = NULL; response_context = NULL;
}
static void respond_devices(const char *json) {
    assert(devices_response != NULL);
    esp_openclaw_node_gateway_result_t result = {.ok = json != NULL, .payload_json = json};
    locked = 1; in_callback = true;
    devices_response(&client, &result, devices_context);
    in_callback = false; locked = 0; devices_response = NULL; devices_context = NULL;
}
static void approve_response(const char *json) {
    assert(approval_response != NULL);
    esp_openclaw_node_gateway_result_t result = {.ok = json != NULL, .payload_json = json};
    locked = 1; in_callback = true;
    approval_response(&client, &result, approval_context);
    in_callback = false; locked = 0; approval_response = NULL; approval_context = NULL;
}
static esp_openclaw_reader_messaging_snapshot_t messaging(esp_openclaw_reader_messaging_state_t expected) {
    esp_openclaw_reader_messaging_snapshot_t snapshot;
    esp_openclaw_reader_messaging_copy(&snapshot);
    assert(snapshot.state == expected);
    return snapshot;
}
static void request_messaging(void) {
    esp_openclaw_reader_messaging_snapshot_t snapshot;
    esp_openclaw_reader_messaging_copy(&snapshot);
    assert(esp_openclaw_reader_messaging_request(snapshot.revision) == ESP_OK);
    messaging(ESP_OPENCLAW_READER_MESSAGING_REQUESTING); step();
    assert(strcmp(last_method, "device.scopes.requestUpgrade") == 0);
    assert(strcmp(last_params, "{\"scopes\":[\"operator.read\",\"operator.write\"]}") == 0);
    approve_response("{\"requestId\":\"approval-one\"}"); step();
    snapshot = messaging(ESP_OPENCLAW_READER_MESSAGING_WAITING);
    assert(strcmp(snapshot.request_id, "approval-one") == 0);
    assert(strcmp(last_method, "device.scopes.waitUpgrade") == 0);
    assert(strcmp(last_params, "{\"requestId\":\"approval-one\"}") == 0);
}
static void chat_reply(const char *json) {
    assert(chat_response != NULL);
    esp_openclaw_node_gateway_result_t result = {.ok = json != NULL, .payload_json = json};
    esp_openclaw_node_gateway_request_cb_t callback = chat_response;
    void *context = chat_context;
    chat_response = NULL; chat_context = NULL;
    callback(&client, &result, context);
}
static esp_openclaw_reader_reply_snapshot_t reply_state(esp_openclaw_reader_reply_state_t expected) {
    esp_openclaw_reader_reply_snapshot_t reply;
    esp_openclaw_reader_reply_copy(&reply);
    assert(reply.state == expected);
    return reply;
}
static unsigned reply_preview(void) {
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    respond("{\"agents\":[{\"id\":\"kitsune\",\"identity\":{\"name\":\"Kitsune\",\"emoji\":\"🦊\"}}]}"); step();
    esp_openclaw_reader_agents_t agents; esp_openclaw_reader_agents_copy(&agents);
    assert(esp_openclaw_reader_conversations_open("kitsune", agents.revision) == ESP_OK); step();
    respond("{\"sessions\":[{\"key\":\"agent:kitsune:main\",\"label\":\"Weekend plans\"}]}"); step();
    esp_openclaw_reader_conversations_t *view = malloc(sizeof(*view)); assert(view != NULL);
    esp_openclaw_reader_conversations_copy(view);
    assert(esp_openclaw_reader_preview_open(0, view->revision) == ESP_OK); step();
    respond("{\"previews\":[{\"key\":\"agent:kitsune:main\",\"status\":\"empty\",\"items\":[]}]}"); step();
    esp_openclaw_reader_conversations_copy(view);
    unsigned revision = view->preview_revision;
    free(view); return revision;
}
static esp_openclaw_reader_reply_snapshot_t prepare_reply(unsigned revision) {
    assert(esp_openclaw_reader_reply_begin(ESP_OPENCLAW_READER_REPLY_CONTINUE, revision) == ESP_OK); step();
    reply_state(ESP_OPENCLAW_READER_REPLY_PREPARING);
    assert(strcmp(last_method, "chat.history") == 0);
    chat_reply("{\"sessionId\":\"session-one\",\"sessionInfo\":{\"key\":\"agent:kitsune:main\",\"agentId\":\"kitsune\",\"sessionId\":\"session-one\",\"activeLeafEntryId\":\"leaf-one\"}}"); step();
    esp_openclaw_reader_reply_snapshot_t reply = reply_state(ESP_OPENCLAW_READER_REPLY_REVIEW);
    assert(reply.can_send && reply.can_read && strcmp(reply.text, "Please continue.") == 0);
    return reply;
}
static esp_openclaw_reader_creation_snapshot_t creation_state(esp_openclaw_reader_creation_state_t expected) {
    esp_openclaw_reader_creation_snapshot_t snapshot;
    esp_openclaw_reader_creation_copy(&snapshot);
    assert(snapshot.state == expected);
    return snapshot;
}
static unsigned empty_chats(void) {
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    respond("{\"agents\":[{\"id\":\"kitsune\",\"name\":\"Kitsune\"}]}"); step();
    esp_openclaw_reader_agents_t agents; esp_openclaw_reader_agents_copy(&agents);
    assert(esp_openclaw_reader_conversations_open("kitsune", agents.revision) == ESP_OK); step();
    respond("{\"sessions\":[]}"); step();
    esp_openclaw_reader_conversations_t *view = malloc(sizeof(*view)); assert(view != NULL);
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_EMPTY);
    unsigned revision = view->revision; free(view); return revision;
}
static void node_connected(uint32_t id) {
    node.id = id; locked = 1; in_callback = true;
    esp_openclaw_reader_node_event(ESP_OPENCLAW_NODE_EVENT_CONNECTED);
    in_callback = false; locked = 0;
}
static void connected(uint32_t id) {
    client.id = id; locked = 1; in_callback = true;
    event_cb(&client, ESP_OPENCLAW_NODE_EVENT_CONNECTED, NULL, NULL);
    in_callback = false; locked = 0;
}
static void disconnected(esp_openclaw_node_disconnected_reason_t reason) {
    client.id = 0;
    esp_openclaw_node_disconnected_event_t event = {.reason = reason};
    locked = 1; in_callback = true;
    event_cb(&client, ESP_OPENCLAW_NODE_EVENT_DISCONNECTED, &event, NULL);
    in_callback = false; locked = 0;
}

static void test_bootstrap(void) {
    const esp_openclaw_reader_config_t config = {
        .display_name = "Test Reader", .model_identifier = "test-board", .tls_server_name = "gateway.example"};
    assert(esp_openclaw_reader_start(&node, &config) == ESP_OK);
    step(); node_connected(11); step(); status("access-needed", false);
    assert(esp_openclaw_reader_setup_code("wrong-code") == ESP_ERR_INVALID_ARG);
    assert(esp_openclaw_reader_setup_code("test-bootstrap") == ESP_OK);
    assert(esp_openclaw_reader_setup_code("test-bootstrap") == ESP_ERR_INVALID_STATE);
    node_connected(12); step(); assert(bootstrap_calls == 0); // Queued authority was revoked.
    assert(esp_openclaw_reader_setup_code("test-bootstrap") == ESP_OK);
    step(); assert(bootstrap_calls == 1 && lease_held && bootstrap_authorize(bootstrap_context));
    node_connected(13); assert(!bootstrap_authorize(bootstrap_context));
    step(); step(); assert(bootstrap_cancels == 1 && !lease_held);
    unsigned previous = bootstrap_calls; step(); step(); assert(bootstrap_calls == previous);
    assert(esp_openclaw_reader_setup_code("test-bootstrap") == ESP_OK);
    step(); assert(bootstrap_calls == 2 && lease_held);
    now += 60000000; assert(!bootstrap_authorize(bootstrap_context));
    step(); step(); assert(bootstrap_cancels == 2 && !lease_held);
    assert(esp_openclaw_reader_setup_code("test-bootstrap") == ESP_OK);
    step(); assert(bootstrap_calls == 3 && bootstrap_authorize(bootstrap_context));
    bootstrap_attempt.state = ESP_OPENCLAW_NODE_CONNECT_ATTEMPT_SUCCEEDED;
    connected(71); step(); assert(!lease_held); status("ready", true);
    assert(esp_openclaw_reader_setup_code("test-bootstrap") == ESP_ERR_INVALID_STATE);
    puts("Reader bootstrap: one-shot admission, revocation, deadline and lease completion passed");
}

static void test_write_restore(bool denied, bool missing, bool retry, bool cancel, bool uri_failure) {
    const esp_openclaw_reader_config_t config = {
        .display_name = "Test Reader", .model_identifier = "test-board", .tls_server_name = "gateway.example"};
    saved_session_present = true;
    connect_result = retry || cancel ? ESP_ERR_NO_MEM : missing ? ESP_ERR_NOT_FOUND : ESP_OK;
    cancel_restore_during_connect = cancel;
    assert(esp_openclaw_reader_start(&node, &config) == ESP_OK);
    step(); node_connected(11); step();
    assert(connects == 1 && registered_write && write_scopes == 1 && queries == 0);
    if (cancel) {
        connect_result = ESP_OK;
        step(); assert(!registered_write && write_scopes == 1 && connects == 2);
        connected(71); step(); status("ready", true); messaging(ESP_OPENCLAW_READER_MESSAGING_OFF);
        assert(queries == 0 && bootstrap_calls == 0);
        puts("Reader restore: cancellation during a failed admission remains read-only");
        return;
    }
    if (retry) {
        connect_result = ESP_OK;
        step(); assert(registered_write && write_scopes == 2 && connects == 2);
        connected(71); step(); messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
        assert(queries == 0 && bootstrap_calls == 0);
        puts("Reader restore: transient allocation failure retains write restoration intent");
        return;
    }
    if (missing) {
        step(); status("access-needed", false);
        assert(!registered_write && connects == 2 && destroys == 1);
        step(); assert(connects == 2 && bootstrap_calls == 0 && queries == 0);
        puts("Reader restore: missing saved token falls back without bootstrap or approval");
        return;
    }
    if (denied) {
        esp_openclaw_node_connect_failed_event_t failure = {.reason = ESP_OPENCLAW_NODE_CONNECT_FAILURE_AUTH_REJECTED};
        event_cb(&client, ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED, &failure, NULL);
        step(); assert(!registered_write && connects == 2 && destroys == 1);
        connected(71); step(); status("ready", true); messaging(ESP_OPENCLAW_READER_MESSAGING_OFF);
        disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST); step();
        connected(72); step(); assert(write_scopes == 1 && queries == 0 && bootstrap_calls == 0);
        puts("Reader restore: insufficient scope falls back read-only once without approval");
        return;
    }
    if (uri_failure) {
        connected(71); fail_uri = &client; step(); status("error", false);
        assert(registered_write && write_scopes == 1);
        disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
        assert(registered_write && write_scopes == 1 && connects == 2);
        connected(72); step(); status("ready", true); messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
        assert(queries == 0 && bootstrap_calls == 0);
        puts("Reader restore: failed connected URI copy retains the saved write grant");
        return;
    }
    connected(71); step(); status("ready", true); messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
    assert(queries == 0 && bootstrap_calls == 0);
    node_connected(12); step(); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    assert(registered_write && write_scopes == 2);
    connected(72); step(); status("ready", true); messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
    assert(queries == 0 && bootstrap_calls == 0);
    puts("Reader restore: saved write access and primary reconnect need no new approval");
}

static void test_identify(void) {
    const esp_openclaw_reader_config_t config = {
        .display_name = "Test Reader", .model_identifier = "test-board", .tls_server_name = "gateway.example"};
    saved_session_present = true; connect_result = ESP_OK;
    assert(esp_openclaw_reader_start(&node, &config) == ESP_OK);
    step(); node_connected(11); step(); connected(71); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    respond_devices("{\"nodes\":[{\"nodeId\":\"test-node\",\"displayName\":\"Board\","
        "\"modelIdentifier\":\"m5stack-m5stickc\",\"connected\":true,\"paired\":true,"
        "\"commands\":[\"display.show\"]}]}"); step();
    esp_openclaw_devices_snapshot_t devices; esp_openclaw_reader_devices_copy(&devices);
    assert(esp_openclaw_reader_identify_begin("test-node", devices.revision) == ESP_OK);
    esp_openclaw_identify_snapshot_t identify; esp_openclaw_reader_identify_copy(&identify);
    assert(identify.can_send && identify.state == ESP_OPENCLAW_IDENTIFY_REVIEW);
    assert(esp_openclaw_reader_identify_send(identify.revision) == ESP_OK); step();
    assert(strcmp(last_method, "node.invoke") == 0);
    char receipt[512];
    snprintf(receipt, sizeof(receipt), "{\"ok\":true,\"nodeId\":\"test-node\","
        "\"command\":\"display.show\",\"payload\":{\"ready\":true,\"heading\":\"Identify\","
        "\"text\":\"%s\",\"generation\":7,\"renderedGeneration\":7,\"rendered\":true}}", identify.text);
    respond(receipt); step(); esp_openclaw_reader_identify_copy(&identify);
    assert(identify.state == ESP_OPENCLAW_IDENTIFY_RENDERED);
    assert(esp_openclaw_reader_identify_begin("test-node", devices.revision) == ESP_OK);
    esp_openclaw_reader_identify_copy(&identify);
    node_connected(12); // SDK invalidation must fence Send before the worker runs.
    assert(esp_openclaw_reader_identify_send(identify.revision) == ESP_ERR_INVALID_STATE);
    esp_openclaw_reader_identify_copy(&identify); assert(!identify.can_send);
    puts("Reader Identify: approved write dispatch, rendered result and immediate SDK invalidation passed");
}

static void test_text_draft(void) {
    const esp_openclaw_reader_config_t config = {
        .display_name = "Test Reader", .model_identifier = "test-board", .tls_server_name = "gateway.example"};
    saved_session_present = true; connect_result = ESP_OK;
    assert(esp_openclaw_reader_start(&node, &config) == ESP_OK);
    step(); node_connected(11); step(); connected(71); step();
    unsigned preview = reply_preview();
    esp_openclaw_reader_reply_snapshot_t before = prepare_reply(preview);
    char maximum[160]; memset(maximum, 'a', sizeof(maximum));
    const char embedded[] = {'a', 0, 'b'};
    const char invalid[] = {(char)0xc0, (char)0x80};
    assert(esp_openclaw_reader_reply_begin_text(NULL, 1, preview) == ESP_ERR_INVALID_ARG);
    assert(esp_openclaw_reader_reply_begin_text("", 0, preview) == ESP_ERR_INVALID_ARG);
    assert(esp_openclaw_reader_reply_begin_text(" \n\t", 3, preview) == ESP_ERR_INVALID_ARG);
    assert(esp_openclaw_reader_reply_begin_text(embedded, sizeof(embedded), preview) == ESP_ERR_INVALID_ARG);
    assert(esp_openclaw_reader_reply_begin_text(invalid, sizeof(invalid), preview) == ESP_ERR_INVALID_ARG);
    assert(esp_openclaw_reader_reply_begin_text(maximum, sizeof(maximum), preview) == ESP_ERR_INVALID_ARG);
    esp_openclaw_reader_reply_snapshot_t unchanged = reply_state(ESP_OPENCLAW_READER_REPLY_REVIEW);
    assert(unchanged.revision == before.revision && strcmp(unchanged.text, before.text) == 0);
    assert(esp_openclaw_reader_reply_begin_text(maximum, sizeof(maximum) - 1, preview) == ESP_OK);
    step(); chat_reply("{\"sessionId\":\"session-one\",\"sessionInfo\":{\"key\":\"agent:kitsune:main\",\"agentId\":\"kitsune\",\"sessionId\":\"session-one\",\"activeLeafEntryId\":\"leaf-one\"}}"); step();
    before = reply_state(ESP_OPENCLAW_READER_REPLY_REVIEW); assert(strlen(before.text) == 159);
    char text[] = "Please reply with OK. 🦊";
    assert(esp_openclaw_reader_reply_begin_text(text, strlen(text), preview - 1) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_reply_begin_text(text, strlen(text), preview) == ESP_OK);
    memset(text, 'x', strlen(text)); // Preparation captured caller-owned bytes.
    step(); chat_reply("{\"sessionId\":\"session-one\",\"sessionInfo\":{\"key\":\"agent:kitsune:main\",\"agentId\":\"kitsune\",\"sessionId\":\"session-one\",\"activeLeafEntryId\":\"leaf-one\"}}"); step();
    before = reply_state(ESP_OPENCLAW_READER_REPLY_REVIEW);
    assert(strcmp(before.text, "Please reply with OK. 🦊") == 0);
    assert(esp_openclaw_reader_reply_send(before.revision) == ESP_OK);
    assert(esp_openclaw_reader_reply_send(before.revision) == ESP_ERR_INVALID_STATE);
    step(); assert(strcmp(last_method, "chat.send") == 0);
    cJSON *params = cJSON_Parse(last_params); assert(params != NULL);
    assert(strcmp(cJSON_GetObjectItemCaseSensitive(params, "message")->valuestring, "Please reply with OK. 🦊") == 0);
    cJSON_Delete(params); chat_reply(NULL); step();
    puts("Reader text drafts: UTF-8 boundaries, immutable input, stale review and single Send passed");
}

static void test_snapshot_cap_failure(void) {
    expect_snapshot_caps = true;
    esp_openclaw_reader_config_t config = {.display_name = "Test Reader", .model_identifier = "test-board",
        .tls_server_name = "gateway.example", .compact_gateway_snapshots = true};
    assert(esp_openclaw_reader_start(&node, &config) == ESP_OK);
    config.compact_gateway_snapshots = false;
    fail_snapshot_cap = 1;
    node_connected(11); step();
    assert(creates == 1 && destroys == 1 && scopes == 0 && connects == 0);
    fail_snapshot_cap = -1; step();
    assert(creates == 2 && snapshot_caps == 15 && scopes == 1 && connects == 1);
    puts("Compact snapshots: partial registration is discarded; retry preserves copied config");
}

int main(int argc, char **argv) {
    if (argc == 2 && strcmp(argv[1], "compact-snapshot-failure") == 0) { test_snapshot_cap_failure(); return 0; }
    expect_snapshot_caps = argc == 2 && strcmp(argv[1], "compact-snapshots") == 0;
    size_t page_size = argc == 2 && strcmp(argv[1], "small-pages") == 0 ? 4 :
        argc == 2 && strcmp(argv[1], "compact-pages") == 0 ? 2 : 8;
    if (argc == 2 && strcmp(argv[1], "text-draft") == 0) { test_text_draft(); return 0; }
    if (argc == 2 && strcmp(argv[1], "identify") == 0) { test_identify(); return 0; }
    if (argc == 2 && strcmp(argv[1], "bootstrap") == 0) { test_bootstrap(); return 0; }
    if (argc == 2 && strncmp(argv[1], "restore", 7) == 0) {
        test_write_restore(strcmp(argv[1], "restore-denied") == 0, strcmp(argv[1], "restore-missing") == 0,
            strcmp(argv[1], "restore-retry") == 0, strcmp(argv[1], "restore-cancel") == 0,
            strcmp(argv[1], "restore-uri") == 0); return 0;
    }
    status("unavailable", false);
    esp_openclaw_devices_snapshot_t devices;
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_ERROR);
    assert(esp_openclaw_reader_devices_refresh() == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_start(NULL, NULL) == ESP_ERR_INVALID_ARG);
    char long_name[129]; memset(long_name, 'a', sizeof(long_name) - 1); long_name[128] = '\0';
    esp_openclaw_reader_config_t config = {.display_name = long_name};
    assert(esp_openclaw_reader_start(&node, &config) == ESP_ERR_INVALID_ARG);
    config = (esp_openclaw_reader_config_t){.session_page_size = ESP_OPENCLAW_DIRECTORY_PAGE_SIZE + 1};
    assert(esp_openclaw_reader_start(&node, &config) == ESP_ERR_INVALID_ARG);
    char name[] = "Test Reader", model[] = "test-board", tls[] = "gateway.example";
    config = (esp_openclaw_reader_config_t){.display_name = name, .model_identifier = model, .tls_server_name = tls};
    config.session_page_size = page_size == 8 ? 0 : page_size;
    config.compact_gateway_snapshots = expect_snapshot_caps;
    assert(esp_openclaw_reader_start(&node, &config) == ESP_OK);
    config.session_page_size = 1;
    config.compact_gateway_snapshots = false;
    memset(name, 'x', sizeof(name) - 1); memset(model, 'x', sizeof(model) - 1); memset(tls, 'x', sizeof(tls) - 1);
    assert(esp_openclaw_reader_start(&node, &config) == ESP_ERR_INVALID_STATE);
    step(); status("offline", false); assert(creates == 0);
    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_OFFLINE && queries == 0);
    esp_openclaw_reader_devices_close();

    node_connected(11); create_result = ESP_ERR_NO_MEM;
    step(); status("error", false); assert(connects == 0);
    step(); status("access-needed", false); assert(creates == 2 && scopes == 1 && connects == 1);
    step(); assert(connects == 1); // Missing handoff does not become an auth retry loop.

    node_connected(12); connect_result = ESP_OK;
    step(); status("connecting", false); connected(71); step(); status("ready", true);
    assert(creates == 2 && scopes == 1 && destroys == 0); // Reuse the saved-session handle.
    node.id = 0; status("offline", false); // Readiness cannot outlive the primary transport.
    esp_openclaw_reader_node_event(ESP_OPENCLAW_NODE_EVENT_DISCONNECTED);
    disconnect_result = ESP_ERR_INVALID_STATE;
    step(); assert(disconnects == 1);
    disconnect_result = ESP_OK;
    node_connected(13); step(); assert(disconnects == 2 && connects == 2);
    connected(72); status("connecting", false); // A late old-generation handshake is not current.
    step(); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED);
    step(); connected(73); step(); status("ready", true);

    node.uri = "ws://gateway-b.example"; node_connected(14);
    step(); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED);
    step(); connected(74); step(); status("access-needed", false); // Old saved Gateway cannot supply this directory.
    step(); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED);
    int before = connects; step(); step(); assert(connects == before);

    node_connected(15); client.uri = node.uri;
    step(); connected(75); step(); status("ready", true);
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST);
    step(); status("connecting", false);
    esp_openclaw_node_connect_failed_event_t failure = {.reason = ESP_OPENCLAW_NODE_CONNECT_FAILURE_AUTH_REJECTED};
    event_cb(&client, ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED, &failure, NULL);
    step(); status("access-needed", false); before = connects; step(); step(); assert(connects == before);

    node_connected(16); disconnect_during_delay = true;
    step(); status("offline", false); assert(connects == before);
    node_connected(17); step(); connected(76); step(); status("ready", true);
    node_connected(18); fail_uri = &node;
    step(); status("error", false); // Allocation failure is not missing access.
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED);
    step(); connected(77); fail_uri = &client;
    step(); status("error", false);
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED);
    before = connects; step(); assert(connects == before + 1);
    connected(78); step(); status("ready", true);
    assert(delays >= connects && destroys == 0);
    agent_status(ESP_OPENCLAW_READER_IDLE, 0);
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    agent_status(ESP_OPENCLAW_READER_LOADING, 0); assert(queries == 1);
    char roster[] = "{\"agents\":[{\"id\":\"kitsune\",\"identity\":{\"name\":\"Kitsune\",\"emoji\":\"🦊\"}}]}";
    respond(roster); memset(roster, 'x', sizeof(roster) - 1); step();
    agent_status(ESP_OPENCLAW_READER_READY, 1);
    esp_openclaw_reader_agents_t snapshot; esp_openclaw_reader_agents_copy(&snapshot);
    assert(strcmp(snapshot.page.agents[0].name, "Kitsune") == 0);

    assert(esp_openclaw_reader_agents_refresh(1) == ESP_OK); step();
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK);
    respond("{\"agents\":[{\"id\":\"old\"}]}"); step();
    agent_status(ESP_OPENCLAW_READER_LOADING, 0); assert(queries == 3);
    respond("{\"agents\":[]}"); step(); agent_status(ESP_OPENCLAW_READER_EMPTY, 0);

    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    node.id = 0; esp_openclaw_reader_node_event(ESP_OPENCLAW_NODE_EVENT_DISCONNECTED);
    agent_status(ESP_OPENCLAW_READER_OFFLINE, 0);
    node.uri = "ws://gateway-c.example"; node_connected(19); step();
    respond("{\"agents\":[{\"id\":\"old\"}]}");
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    client.uri = node.uri; connected(79); step(); agent_status(ESP_OPENCLAW_READER_LOADING, 0);
    respond("{\"agents\":[{\"id\":\"new\"}]}"); step();
    agent_status(ESP_OPENCLAW_READER_READY, 1); esp_openclaw_reader_agents_copy(&snapshot);
    assert(strcmp(snapshot.page.agents[0].id, "new") == 0);

    query_result = ESP_ERR_NO_MEM;
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step(); step();
    agent_status(ESP_OPENCLAW_READER_ERROR, 0); query_result = ESP_OK;
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step(); respond("invalid"); step();
    agent_status(ESP_OPENCLAW_READER_ERROR, 0);
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    char *oversized = malloc(ESP_OPENCLAW_DIRECTORY_MAX_JSON_BYTES + 2);
    memset(oversized, 'x', ESP_OPENCLAW_DIRECTORY_MAX_JSON_BYTES + 1);
    oversized[ESP_OPENCLAW_DIRECTORY_MAX_JSON_BYTES + 1] = '\0';
    respond(oversized); free(oversized); step(); agent_status(ESP_OPENCLAW_READER_TOO_LARGE, 0);

    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step(); now += 15000000;
    before = disconnects; step(); assert(disconnects == before + 1);
    respond(NULL); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(80); step(); agent_status(ESP_OPENCLAW_READER_ERROR, 0);
    before = queries; step(); assert(queries == before); // Explicit refresh after a timed-out request.
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    respond("{\"agents\":[]}"); step(); agent_status(ESP_OPENCLAW_READER_EMPTY, 0);
    /* Browse agent B without changing any node/control session state. */
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    respond("{\"agents\":[{\"id\":\"alpha\"},{\"id\":\"beta\",\"identity\":{\"emoji\":\"🦊\"}}]}"); step();
    esp_openclaw_reader_agents_copy(&snapshot);
    esp_openclaw_reader_home_t home;
    esp_openclaw_reader_home_copy(&home);
    assert(!home.available && home.agent.name[0] == '\0');
    assert(esp_openclaw_reader_conversations_open("beta", snapshot.revision - 1) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_conversations_open("missing", snapshot.revision) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_conversations_open("beta", snapshot.revision) == ESP_OK); step();
    assert(strcmp(last_method, "sessions.list") == 0);
    cJSON *params = cJSON_Parse(last_params);
    assert(strcmp(cJSON_GetObjectItem(params, "agentId")->valuestring, "beta") == 0);
    assert(strcmp(cJSON_GetObjectItem(params, "rowMode")->valuestring, "dashboard") == 0);
    assert(cJSON_GetObjectItem(params, "limit")->valueint == (int)page_size);
    assert(cJSON_IsFalse(cJSON_GetObjectItem(params, "includeGlobal")));
    cJSON_Delete(params);
    respond("{\"sessions\":[{\"key\":\"agent:beta:thread:one\",\"label\":\"One\"},{\"key\":\"agent:beta:thread:two\",\"label\":\"Two\"}],\"offset\":0,\"hasMore\":true,\"nextOffset\":2}"); step();
    esp_openclaw_reader_conversations_t *view = malloc(sizeof(*view));
    assert(view != NULL);
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_READY && view->page.count == 2);
    assert(view->page_size == page_size);
    assert(strcmp(view->agent.id, "beta") == 0 && view->page.next_offset == 2);
    esp_openclaw_reader_home_copy(&home);
    assert(home.available && !home.preview && strcmp(home.agent.name, "beta") == 0);
    assert(strcmp(home.agent.id, "beta") == 0 && strcmp(home.agent.emoji, "🦊") == 0);
    assert(home.directory_revision == snapshot.revision && home.conversation_revision == view->revision);
    unsigned revision = view->revision;
    assert(esp_openclaw_reader_preview_open(2, revision) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_preview_open(0, revision - 1) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_preview_open(0, revision) == ESP_OK); step();
    assert(strcmp(last_method, "sessions.preview") == 0);
    params = cJSON_Parse(last_params);
    assert(strcmp(cJSON_GetArrayItem(cJSON_GetObjectItem(params, "keys"), 0)->valuestring, "agent:beta:thread:one") == 0);
    assert(cJSON_GetObjectItem(params, "limit")->valueint == 4);
    cJSON_Delete(params);
    assert(esp_openclaw_reader_preview_open(1, revision) == ESP_OK);
    respond("{\"previews\":[{\"key\":\"agent:beta:thread:one\",\"status\":\"ok\",\"items\":[{\"role\":\"assistant\",\"text\":\"stale\"}]}]}"); step();
    esp_openclaw_reader_conversations_copy(view);
    assert(view->selected == 1 && view->preview_state == ESP_OPENCLAW_READER_LOADING && view->preview.count == 0);
    esp_openclaw_reader_home_copy(&home);
    assert(home.available && home.preview && home.preview_revision == view->preview_revision);
    unsigned home_revision = home.preview_revision;
    respond("{\"previews\":[{\"key\":\"agent:beta:thread:two\",\"status\":\"missing\",\"items\":[]}]}"); step();
    esp_openclaw_reader_conversations_copy(view);
    assert(view->preview_state == ESP_OPENCLAW_READER_READY && view->preview.status == ESP_OPENCLAW_PREVIEW_MISSING && view->preview.count == 0);

    assert(esp_openclaw_reader_conversations_refresh(2) == ESP_OK); step();
    esp_openclaw_reader_home_copy(&home);
    assert(home.available && !home.preview && home.preview_revision != home_revision);
    params = cJSON_Parse(last_params);
    assert(cJSON_GetObjectItem(params, "offset")->valueint == 2);
    assert(cJSON_GetObjectItem(params, "limit")->valueint == (int)page_size);
    cJSON_Delete(params);
    assert(esp_openclaw_reader_conversations_open("alpha", snapshot.revision) == ESP_OK);
    respond("{\"sessions\":[{\"key\":\"agent:beta:old\"}],\"offset\":2}"); step();
    esp_openclaw_reader_conversations_copy(view);
    assert(strcmp(view->agent.id, "alpha") == 0 && view->state == ESP_OPENCLAW_READER_LOADING && view->page.count == 0);
    respond("{\"sessions\":[{\"key\":\"agent:alpha:main\"}]}"); step();
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_READY && view->page.count == 1);
    assert(esp_openclaw_reader_preview_open(0, view->revision) == ESP_OK); step();
    esp_openclaw_reader_conversations_close();
    esp_openclaw_reader_home_copy(&home);
    assert(!home.available && home.agent.name[0] == '\0');
    respond("{\"previews\":[{\"key\":\"agent:alpha:main\",\"status\":\"empty\",\"items\":[]}]}"); step();
    assert(home.agent.id[0] == '\0' && home.agent.emoji[0] == '\0');
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_IDLE && view->preview.count == 0);
    before = queries; step(); assert(queries == before);

    assert(esp_openclaw_reader_conversations_open("beta", snapshot.revision) == ESP_OK); step();
    node.id = 0; esp_openclaw_reader_node_event(ESP_OPENCLAW_NODE_EVENT_DISCONNECTED);
    esp_openclaw_reader_home_copy(&home);
    assert(!home.available && home.agent.name[0] == '\0');
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_OFFLINE && view->page.count == 0);
    respond("{\"sessions\":[{\"key\":\"agent:beta:stale\"}]}"); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    node_connected(20); step(); connected(81); step();
    /* Reconnect refreshes agents, but never silently reopens the old agent. */
    respond("{\"agents\":[{\"id\":\"beta\"}]}"); step();
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_IDLE && view->page.count == 0);
    esp_openclaw_reader_agents_copy(&snapshot);
    assert(esp_openclaw_reader_conversations_open("beta", snapshot.revision) == ESP_OK); step();
    respond(NULL); step();
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_ERROR && view->page.count == 0);
    query_result = ESP_ERR_NO_MEM;
    assert(esp_openclaw_reader_conversations_refresh(0) == ESP_OK); step(); step();
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_ERROR && view->page.count == 0);
    query_result = ESP_OK;
    assert(esp_openclaw_reader_conversations_refresh(0) == ESP_OK); step();
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK);
    respond("{\"sessions\":[{\"key\":\"agent:beta:stale\"}]}"); step();
    esp_openclaw_reader_conversations_copy(view);
    assert(view->state == ESP_OPENCLAW_READER_IDLE && view->page.count == 0);
    respond("{\"agents\":[{\"id\":\"beta\"}]}"); step();
    free(view);
    before = scopes;
    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    assert(strcmp(last_method, "node.list") == 0 && scopes == before);
    char nodes[] = "{\"nodes\":[{\"nodeId\":\"studio-dial\",\"displayName\":\"Studio Dial\",\"connected\":true}]}";
    respond_devices(nodes); memset(nodes, 'x', sizeof(nodes) - 1); step();
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_READY && devices.count == 1);
    assert(strcmp(devices.devices[0].name, "Studio Dial") == 0);
    assert(!devices.devices[0].paired_known);
    assert(!devices.devices[0].commands_known && !devices.devices[0].display_show && !devices.devices[0].display_status);

    /* Full inventory DOMs exceed this budget; one node at a time fits. */
    char inventory[20000], padding[701];
    memset(padding, 'x', sizeof(padding) - 1); padding[sizeof(padding) - 1] = '\0';
    size_t used = append_fixture(inventory, sizeof(inventory), 0, "{\"nodes\":[");
    for (unsigned n = 0; n < 10; ++n) {
        used = append_fixture(inventory, sizeof(inventory), used,
            "%s{\"nodeId\":\"node-%u\",\"displayName\":\"Display %u\",\"modelIdentifier\":\"lilygo-t-embed\","
            "\"connected\":true,\"paired\":true,\"commands\":[\"display.show\",\"display.status\"],\"extra\":[", n ? "," : "", n, n);
        for (unsigned k = 0; k < 12; ++k)
            used = append_fixture(inventory, sizeof(inventory), used,
                "%s{\"name\":\"ignored\",\"value\":123}", k ? "," : "");
        used = append_fixture(inventory, sizeof(inventory), used, "],\"padding\":\"%s\"}", padding);
    }
    used = append_fixture(inventory, sizeof(inventory), used, "]}");
    assert(used < sizeof(inventory));
    cJSON_Hooks json_hooks = {.malloc_fn = limited_json_malloc, .free_fn = limited_json_free};
    cJSON_InitHooks(&json_hooks);
    assert(cJSON_Parse(inventory) == NULL && json_allocated == 0);
    json_peak = json_alloc_calls = 0;
    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    respond_devices(inventory); step();
    cJSON_InitHooks(NULL);
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_READY && devices.count == 10);
    assert(devices.devices[9].display_show && devices.devices[9].display_status);
    assert(json_allocated == 0 && json_peak < 8192);
    printf("Device inventory: %zu-byte ten-node list, peak JSON allocation %zu bytes\n", used, json_peak);
    size_t allocations_per_node = json_alloc_calls / 10;
    assert(allocations_per_node > 0 && json_alloc_calls % 10 == 0);
    for (size_t node_index = 0; node_index < 10; ++node_index) {
        assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
        json_alloc_calls = 0; json_fail_after = node_index * allocations_per_node;
        cJSON_InitHooks(&json_hooks);
        respond_devices(inventory); step();
        cJSON_InitHooks(NULL); json_fail_after = SIZE_MAX;
        esp_openclaw_reader_devices_copy(&devices);
        assert(devices.state == ESP_OPENCLAW_DEVICES_ERROR && devices.count == 0 && json_allocated == 0);
        assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
        respond_devices(inventory); step();
        esp_openclaw_reader_devices_copy(&devices);
        assert(devices.state == ESP_OPENCLAW_DEVICES_READY && devices.count == 10);
    }

    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    respond_devices("{\"nodes\":[{\"nodeId\":\"display-node\",\"commands\":[\"device.info\",\"display.show\",\"display.status\"]}]}"); step();
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_READY && devices.count == 1);
    assert(devices.devices[0].commands_known && devices.devices[0].display_show && devices.devices[0].display_status);

    const char *unknown_commands[] = {
        "null", "42", "\"display.show\"", "[\"display.show\",false]",
        "[\"display.show\",\"\"]", "[\"display.show\"],\"commands\":[]",
    };
    for (size_t i = 0; i < sizeof(unknown_commands) / sizeof(unknown_commands[0]); ++i) {
        char json[256];
        snprintf(json, sizeof(json), "{\"nodes\":[{\"nodeId\":\"display-node\",\"commands\":%s}]}", unknown_commands[i]);
        assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
        respond_devices(json); step();
        esp_openclaw_reader_devices_copy(&devices);
        assert(devices.state == ESP_OPENCLAW_DEVICES_READY && devices.count == 1);
        assert(!devices.devices[0].commands_known && !devices.devices[0].display_show && !devices.devices[0].display_status);
    }
    const char *no_display_commands[] = {"[]", "[\"display.show.extra\",\"Display.Show\",\"display.status \"]"};
    for (size_t i = 0; i < sizeof(no_display_commands) / sizeof(no_display_commands[0]); ++i) {
        char json[256];
        snprintf(json, sizeof(json), "{\"nodes\":[{\"nodeId\":\"display-node\",\"commands\":%s}]}", no_display_commands[i]);
        assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
        respond_devices(json); step();
        esp_openclaw_reader_devices_copy(&devices);
        assert(devices.devices[0].commands_known && !devices.devices[0].display_show && !devices.devices[0].display_status);
    }
    for (int oversized = 0; oversized < 2; ++oversized) {
        cJSON *root = cJSON_CreateObject(), *array = cJSON_AddArrayToObject(root, "nodes");
        cJSON *device = cJSON_CreateObject();
        cJSON_AddItemToArray(array, device);
        cJSON_AddStringToObject(device, "nodeId", "display-node");
        cJSON *commands = cJSON_AddArrayToObject(device, "commands");
        cJSON_AddItemToArray(commands, cJSON_CreateString("display.show"));
        if (oversized == 0) {
            for (int i = 0; i < 256; ++i) cJSON_AddItemToArray(commands, cJSON_CreateString("other"));
        } else {
            char command[130]; memset(command, 'x', sizeof(command) - 1); command[sizeof(command) - 1] = '\0';
            cJSON_AddItemToArray(commands, cJSON_CreateString(command));
        }
        char *json = cJSON_PrintUnformatted(root);
        assert(json != NULL);
        assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
        respond_devices(json); cJSON_free(json); cJSON_Delete(root); step();
        esp_openclaw_reader_devices_copy(&devices);
        assert(devices.state == ESP_OPENCLAW_DEVICES_READY && devices.count == 1);
        assert(!devices.devices[0].commands_known && !devices.devices[0].display_show && !devices.devices[0].display_status);
    }
    const char *invalid_device_json[] = {
        "{\"nodes\":[{\"nodeId\":\"same\"},{\"nodeId\":\"same\"}]}",
        "{\"nodes\":null,\"nodes\":[]}",
        "{\"nodes\":[{\"nodeId\":\"valid\"}],\"ignored\":[1,]}",
        "{\"nodes\":[{\"nodeId\":\"valid\"}]} trailing",
        "{\"nodes\":[{\"nodeId\":\"display-node\",\"commands\":[\"display.show\\u0000.extra\"]}]}",
        "{\"nodes\":[{\"nodeId\":\"display-node\\u0000other\"}]}",
        "{\"nodes\":[{\"nodeId\":\"display-node\",\"displayName\":\"\x80\"}]}",
        "{\"nodes\":[],\"extra\":[[[[[[[[[[[[[[[[]]]]]]]]]]]]]]]]}",
    };
    for (size_t i = 0; i < sizeof(invalid_device_json) / sizeof(invalid_device_json[0]); ++i) {
        assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
        respond_devices(invalid_device_json[i]); step();
        esp_openclaw_reader_devices_copy(&devices);
        assert(devices.state == ESP_OPENCLAW_DEVICES_ERROR && devices.count == 0);
    }
    for (unsigned count = 0; count <= 17; count += count == 0 ? 16 : 1) {
        used = append_fixture(inventory, sizeof(inventory), 0, "{\"nodes\":[");
        for (unsigned n = 0; n < count; ++n)
            used = append_fixture(inventory, sizeof(inventory), used,
                "%s{\"nodeId\":\"node-%u\"}", n ? "," : "", n);
        append_fixture(inventory, sizeof(inventory), used, "]}");
        assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
        respond_devices(inventory); step();
        esp_openclaw_reader_devices_copy(&devices);
        assert(devices.state == (count == 0 ? ESP_OPENCLAW_DEVICES_EMPTY :
            count == 16 ? ESP_OPENCLAW_DEVICES_READY : ESP_OPENCLAW_DEVICES_TOO_LARGE));
        assert(devices.count == (count <= 16 ? count : 0));
    }
    for (unsigned depth = 16; depth <= 17; ++depth) {
        used = append_fixture(inventory, sizeof(inventory), 0, "{\"nodes\":[{\"nodeId\":\"depth\"}],\"extra\":");
        for (unsigned i = 1; i < depth; ++i) inventory[used++] = '[';
        inventory[used++] = '0';
        for (unsigned i = 1; i < depth; ++i) inventory[used++] = ']';
        inventory[used++] = '}'; inventory[used] = '\0';
        assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
        respond_devices(inventory); step();
        esp_openclaw_reader_devices_copy(&devices);
        assert(devices.state == (depth == 16 ? ESP_OPENCLAW_DEVICES_READY : ESP_OPENCLAW_DEVICES_ERROR));
    }
    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    respond_devices("{\"n\\u006fdes\":[{\"nodeId\":\"first\",\"nodeId\":\"second\"}],\"nodes\":[]}"); step();
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_READY && devices.count == 1);
    assert(strcmp(devices.devices[0].id, "first") == 0);
    assert(scopes == before);

    /* Agent browsing can finish while a canceled inventory callback drains. */
    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    esp_openclaw_reader_devices_close();
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    respond("{\"agents\":[{\"id\":\"beta\"}]}"); step();
    respond_devices("{\"nodes\":[{\"nodeId\":\"stale\"}]}"); step();
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_IDLE && devices.count == 0);

    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    esp_openclaw_reader_devices_close();
    assert(esp_openclaw_reader_devices_refresh() == ESP_OK);
    now += 15000000; timers[0].callback(timers[0].arg);
    before = disconnects; step();
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_TIMEOUT && disconnects == before);
    before = queries;
    respond_devices("{\"nodes\":[{\"nodeId\":\"late\"}]}"); step();
    assert(queries == before);
    esp_openclaw_reader_devices_copy(&devices); assert(devices.count == 0);

    /* A response can arrive after its deadline but before the timeout poll. */
    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    unsigned timeouts_before = device_timeouts;
    now += 15000000;
    respond_devices("{\"nodes\":[{\"nodeId\":\"late-before-poll\"}]}"); step();
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_TIMEOUT && devices.count == 0);
    assert(device_timeouts == timeouts_before + 1);
    step(); assert(device_timeouts == timeouts_before + 1);

    assert(esp_openclaw_reader_devices_refresh() == ESP_OK); step();
    node.id = 0; esp_openclaw_reader_node_event(ESP_OPENCLAW_NODE_EVENT_DISCONNECTED);
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_OFFLINE && devices.count == 0);
    step(); respond_devices("{\"nodes\":[{\"nodeId\":\"old-gateway\"}]}");
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    node_connected(21); step(); connected(82); step();
    respond("{\"agents\":[{\"id\":\"beta\"}]}"); step();
    respond_devices("{\"nodes\":[]}"); step();
    esp_openclaw_reader_devices_copy(&devices);
    assert(devices.state == ESP_OPENCLAW_DEVICES_EMPTY && devices.count == 0);
    esp_openclaw_reader_devices_close();
    /* Approval waits coexist with browsing and outlive normal read deadlines. */
    esp_openclaw_reader_messaging_snapshot_t access = messaging(ESP_OPENCLAW_READER_MESSAGING_OFF);
    assert(esp_openclaw_reader_messaging_request(access.revision + 1) == ESP_ERR_INVALID_STATE);
    request_messaging();
    access = messaging(ESP_OPENCLAW_READER_MESSAGING_WAITING);
    assert(esp_openclaw_reader_messaging_request(access.revision) == ESP_ERR_INVALID_STATE);
    before = disconnects;
    now += 16000000; step(); assert(disconnects == before);
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    respond("{\"agents\":[{\"id\":\"beta\"}]}"); step();
    agent_status(ESP_OPENCLAW_READER_READY, 1);
    approve_response("{\"requestId\":\"approval-one\",\"status\":\"rejected\"}"); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_REJECTED); status("ready", true); assert(write_scopes == 0);

    const char *invalid_approvals[] = {
        "{\"requestId\":\"other\",\"status\":\"approved\",\"deviceToken\":\"test-approved-token\",\"scopes\":[\"operator.read\",\"operator.write\"]}",
        "{\"requestId\":\"approval-one\",\"status\":\"approved\",\"deviceToken\":\"test-approved-token\",\"scopes\":[\"operator.read\"]}",
        "{\"requestId\":\"approval-one\",\"status\":\"approved\",\"deviceToken\":\"\",\"scopes\":[\"operator.read\",\"operator.write\"]}",
        "not JSON",
        "{\"requestId\":\"approval-one\",\"status\":\"approved\",\"deviceToken\":\"test-approved-token\",\"scopes\":[\"operator.read\",\"operator.write\"]} trailing",
        "{\"requestId\":\"approval-one\\u0000other\",\"status\":\"approved\",\"deviceToken\":\"test-approved-token\",\"scopes\":[\"operator.read\",\"operator.write\"]}",
        "{\"extra\":[[[[]]]]}",
    };
    for (size_t i = 0; i < sizeof(invalid_approvals) / sizeof(invalid_approvals[0]); ++i) {
        request_messaging(); approve_response(invalid_approvals[i]); step();
        messaging(ESP_OPENCLAW_READER_MESSAGING_ERROR); status("ready", true); assert(write_scopes == 0);
    }
    request_messaging();
    approve_response("{\"requestId\":\"approval-one\",\"status\":\"expired\"}"); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_EXPIRED); status("ready", true);

    const char *approved = "{\"requestId\":\"approval-one\",\"status\":\"approved\",\"deviceToken\":\"test-approved-token\",\"scopes\":[\"operator.read\",\"operator.write\"]}";
    request_messaging(); access = messaging(ESP_OPENCLAW_READER_MESSAGING_WAITING);
    assert(esp_openclaw_reader_messaging_cancel(access.revision - 1) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_messaging_cancel(access.revision) == ESP_OK);
    messaging(ESP_OPENCLAW_READER_MESSAGING_OFF); step();
    approve_response(approved); // Approval arriving after local cancel must never apply.
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    assert(write_scopes == 0); connected(83); step();
    respond("{\"agents\":[]}"); step(); status("ready", true);

    request_messaging(); approve_response(approved); step();
    access = messaging(ESP_OPENCLAW_READER_MESSAGING_CONNECTING);
    assert(write_scopes == 0); // Still on the original transport until it closes.
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    assert(write_scopes == 1 && last_source == ESP_OPENCLAW_NODE_CONNECT_SOURCE_DEVICE_TOKEN);
    messaging(ESP_OPENCLAW_READER_MESSAGING_CONNECTING); // Queue admission is not successful auth.
    connected(84); step(); messaging(ESP_OPENCLAW_READER_MESSAGING_READY); status("ready", true);
    respond("{\"agents\":[]}"); step();
    assert(esp_openclaw_reader_messaging_cancel(access.revision) == ESP_ERR_INVALID_STATE);

    client.id = 0; messaging(ESP_OPENCLAW_READER_MESSAGING_CONNECTING);
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_CONNECTING);
    assert(last_source == ESP_OPENCLAW_NODE_CONNECT_SOURCE_SAVED_SESSION);
    connected(85); step(); messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
    respond("{\"agents\":[]}"); step();

    // Primary reconnect invalidates write intent and reconstructs a read-only client.
    node_connected(22); messaging(ESP_OPENCLAW_READER_MESSAGING_OFF); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    assert(!registered_write && destroys == 1);
    connected(86); step(); respond("{\"agents\":[]}"); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_OFF); status("ready", true);

    request_messaging(); now += 315000000; before = disconnects; step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_EXPIRED); assert(disconnects == before + 1);
    approve_response(approved); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    assert(write_scopes == 1); connected(87); step(); respond("{\"agents\":[]}"); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_EXPIRED); status("ready", true);

    request_messaging(); approve_response(approved); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    access = messaging(ESP_OPENCLAW_READER_MESSAGING_CONNECTING);
    assert(esp_openclaw_reader_messaging_cancel(access.revision) == ESP_OK); step();
    // Even a late handshake cannot restore canceled authority.
    connected(88); step(); messaging(ESP_OPENCLAW_READER_MESSAGING_OFF);
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    assert(!registered_write && destroys == 2);
    connected(89); step(); respond("{\"agents\":[]}"); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_OFF); status("ready", true);

    request_messaging(); approve_response(approved); step();
    connect_result = ESP_ERR_NO_MEM;
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_CONNECTING);
    connect_result = ESP_OK; step();
    assert(last_source == ESP_OPENCLAW_NODE_CONNECT_SOURCE_DEVICE_TOKEN);
    connected(90); step(); respond("{\"agents\":[]}"); step();
    access = messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
    assert(esp_openclaw_reader_messaging_cancel(access.revision) == ESP_OK);
    messaging(ESP_OPENCLAW_READER_MESSAGING_OFF); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    assert(!registered_write && destroys == 3);
    connected(91); step(); respond("{\"agents\":[]}"); step();
    status("ready", true);

    request_messaging(); approve_response(approved); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    failure.reason = ESP_OPENCLAW_NODE_CONNECT_FAILURE_AUTH_REJECTED;
    event_cb(&client, ESP_OPENCLAW_NODE_EVENT_CONNECT_FAILED, &failure, NULL); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_ERROR);
    assert(!registered_write && destroys == 4);
    assert(last_source == ESP_OPENCLAW_NODE_CONNECT_SOURCE_SAVED_SESSION);
    connected(92); step(); respond("{\"agents\":[]}"); step();
    status("ready", true);

    // The approved token is already rotated when its callback precedes a loss.
    request_messaging();
    approve_response(approved);
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST);
    step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_CONNECTING);
    assert(last_source == ESP_OPENCLAW_NODE_CONNECT_SOURCE_DEVICE_TOKEN);
    connected(93); step(); respond("{\"agents\":[]}"); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_READY); status("ready", true);

    access = messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
    assert(esp_openclaw_reader_messaging_cancel(access.revision) == ESP_OK); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(94); step(); respond("{\"agents\":[]}"); step();

    // A stalled read still reports its deadline without aborting a live grant.
    request_messaging();
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    before = disconnects; now += 15000000; step();
    agent_status(ESP_OPENCLAW_READER_ERROR, 0);
    messaging(ESP_OPENCLAW_READER_MESSAGING_WAITING); assert(disconnects == before);
    approve_response(approved); step();
    respond(NULL); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(95); step(); messaging(ESP_OPENCLAW_READER_MESSAGING_READY); status("ready", true);

    access = messaging(ESP_OPENCLAW_READER_MESSAGING_READY);
    assert(esp_openclaw_reader_messaging_cancel(access.revision) == ESP_OK); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(96); step();

    // Canceling a rejected connect queue restores a usable read-only session.
    request_messaging(); approve_response(approved); step();
    connect_result = ESP_ERR_NO_MEM;
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    access = messaging(ESP_OPENCLAW_READER_MESSAGING_CONNECTING);
    assert(esp_openclaw_reader_messaging_cancel(access.revision) == ESP_OK);
    connect_result = ESP_OK; step(); connected(97); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_OFF); status("ready", true);

    request_messaging();
    assert(esp_openclaw_reader_agents_refresh(0) == ESP_OK); step();
    now += 15000000; step();
    agent_status(ESP_OPENCLAW_READER_ERROR, 0); messaging(ESP_OPENCLAW_READER_MESSAGING_WAITING);
    before = disconnects;
    approve_response("{\"requestId\":\"approval-one\",\"status\":\"rejected\"}"); step();
    messaging(ESP_OPENCLAW_READER_MESSAGING_REJECTED); assert(disconnects == before + 1);
    respond(NULL); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(98); step(); status("ready", true);
    // A reply needs current write authority and an exact, still-visible preview.
    unsigned preview = reply_preview();
    assert(esp_openclaw_reader_reply_begin(ESP_OPENCLAW_READER_REPLY_CONTINUE, preview) == ESP_ERR_INVALID_STATE);
    request_messaging(); approve_response(approved); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(99); step(); respond("{\"agents\":[]}"); step();
    preview = reply_preview();
    assert(esp_openclaw_reader_reply_begin(ESP_OPENCLAW_READER_REPLY_CONTINUE, preview - 1) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_reply_begin(ESP_OPENCLAW_READER_REPLY_PRESET_COUNT, preview) == ESP_ERR_INVALID_ARG);

    // Closing a draft releases only its view; a late accepted history reply is safe.
    assert(esp_openclaw_reader_reply_begin(ESP_OPENCLAW_READER_REPLY_CONTINUE, preview) == ESP_OK); step();
    esp_openclaw_reader_reply_snapshot_t reply = reply_state(ESP_OPENCLAW_READER_REPLY_PREPARING);
    esp_openclaw_reader_reply_close(reply.revision); reply_state(ESP_OPENCLAW_READER_REPLY_IDLE);
    chat_reply(NULL); step(); reply_state(ESP_OPENCLAW_READER_REPLY_IDLE);

    reply = prepare_reply(preview);
    assert(strcmp(reply.agent.name, "Kitsune") == 0 && strcmp(reply.title, "Weekend plans") == 0);
    assert(esp_openclaw_reader_reply_send(reply.revision - 1) == ESP_ERR_INVALID_STATE);
    // A refreshed/changed preview revokes the reviewed draft before worker polling.
    assert(esp_openclaw_reader_reply_read(reply.revision) == ESP_OK);
    assert(esp_openclaw_reader_reply_send(reply.revision) == ESP_ERR_INVALID_STATE); step();
    reply_state(ESP_OPENCLAW_READER_REPLY_FAILED);
    respond("{\"previews\":[{\"key\":\"agent:kitsune:main\",\"status\":\"empty\",\"items\":[]}]}"); step();
    preview = reply_preview(); reply = prepare_reply(preview);
    query_result = ESP_ERR_NO_MEM;
    assert(esp_openclaw_reader_reply_send(reply.revision) == ESP_OK); step();
    query_result = ESP_OK; reply = reply_state(ESP_OPENCLAW_READER_REPLY_REVIEW); assert(reply.can_send);
    step(); reply = reply_state(ESP_OPENCLAW_READER_REPLY_REVIEW);
    assert(strcmp(reply.detail, "Could not queue. Try Send again.") == 0);
    assert(esp_openclaw_reader_reply_send(reply.revision) == ESP_OK);
    assert(esp_openclaw_reader_reply_send(reply.revision) == ESP_ERR_INVALID_STATE);
    reply = reply_state(ESP_OPENCLAW_READER_REPLY_SENDING);
    esp_openclaw_reader_reply_close(reply.revision); step(); // Back before worker admission retains Send.
    reply = reply_state(ESP_OPENCLAW_READER_REPLY_SENDING);
    assert(strcmp(last_method, "chat.send") == 0);
    params = cJSON_Parse(last_params); assert(params != NULL);
    assert(strcmp(cJSON_GetObjectItem(params, "agentId")->valuestring, "kitsune") == 0);
    assert(strcmp(cJSON_GetObjectItem(params, "sessionKey")->valuestring, "agent:kitsune:main") == 0);
    assert(strcmp(cJSON_GetObjectItem(params, "sessionId")->valuestring, "session-one") == 0);
    assert(strcmp(cJSON_GetObjectItem(params, "expectedLeafEntryId")->valuestring, "leaf-one") == 0);
    assert(strcmp(cJSON_GetObjectItem(params, "message")->valuestring, "Please continue.") == 0);
    char run[33]; strcpy(run, cJSON_GetObjectItem(params, "idempotencyKey")->valuestring);
    cJSON_Delete(params);
    assert(esp_openclaw_reader_reply_begin(ESP_OPENCLAW_READER_REPLY_SUMMARIZE, preview) == ESP_ERR_INVALID_STATE);
    char event[400]; snprintf(event, sizeof(event), "{\"runId\":\"%s\",\"status\":\"started\"}", run);
    chat_reply(event); step(); reply = reply_state(ESP_OPENCLAW_READER_REPLY_ACCEPTED);
    // Reading is independent; a stalled read must not sever a running reply.
    assert(esp_openclaw_reader_reply_read(reply.revision) == ESP_OK); step();
    before = disconnects; now += 15000000; step(); assert(disconnects == before);
    reply_state(ESP_OPENCLAW_READER_REPLY_ACCEPTED);
    snprintf(event, sizeof(event), "{\"runId\":\"%s\",\"sessionKey\":\"agent:kitsune:main\",\"agentId\":\"kitsune\",\"seq\":1,\"state\":\"final\"}", run);
    gateway_event_cb(&client, "chat", event, NULL); step();
    reply = reply_state(ESP_OPENCLAW_READER_REPLY_SENT); assert(disconnects == before + 1);
    respond(NULL); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    reply_state(ESP_OPENCLAW_READER_REPLY_SENT); connected(100); step();

    // An admitted send with no conclusive response must never become retryable.
    preview = reply_preview(); reply = prepare_reply(preview);
    assert(esp_openclaw_reader_reply_send(reply.revision) == ESP_OK); step();
    before = queries;
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST); step();
    reply = reply_state(ESP_OPENCLAW_READER_REPLY_UNKNOWN); assert(!reply.can_send && !reply.can_read);
    esp_openclaw_reader_reply_close(reply.revision); reply_state(ESP_OPENCLAW_READER_REPLY_UNKNOWN);
    chat_reply(NULL); step(); assert(queries == before); // No automatic replay.
    connected(101); step(); respond("{\"agents\":[]}"); step();
    reply = reply_state(ESP_OPENCLAW_READER_REPLY_UNKNOWN);
    assert(esp_openclaw_reader_reply_read(reply.revision) == ESP_ERR_INVALID_STATE);
    preview = reply_preview(); reply = prepare_reply(preview);
    assert(esp_openclaw_reader_reply_send(reply.revision) == ESP_OK); step();
    params = cJSON_Parse(last_params); assert(params != NULL);
    strcpy(run, cJSON_GetObjectItem(params, "idempotencyKey")->valuestring); cJSON_Delete(params);
    snprintf(event, sizeof(event), "{\"runId\":\"%s\",\"status\":\"ok\"}", run);
    chat_reply(event); step(); reply = reply_state(ESP_OPENCLAW_READER_REPLY_SENT);
    assert(reply.can_read && !reply.can_send);
    assert(esp_openclaw_reader_reply_read(reply.revision) == ESP_OK); step();
    assert(strcmp(last_method, "sessions.preview") == 0);
    respond("{\"previews\":[{\"key\":\"agent:kitsune:main\",\"status\":\"ok\",\"items\":[{\"role\":\"assistant\",\"text\":\"Next step\"}]}]}"); step();
    reply = reply_state(ESP_OPENCLAW_READER_REPLY_SENT); assert(reply.preview_revision == preview);

    // A primary replacement between Send and worker admission cannot send on the old target.
    preview = reply_preview(); reply = prepare_reply(preview);
    assert(esp_openclaw_reader_reply_send(reply.revision) == ESP_OK);
    before = queries; node_connected(23); step();
    reply = reply_state(ESP_OPENCLAW_READER_REPLY_FAILED); assert(queries == before && chat_response == NULL);
    esp_openclaw_reader_reply_close(reply.revision); step(); reply_state(ESP_OPENCLAW_READER_REPLY_IDLE);
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(102); step(); respond("{\"agents\":[]}"); step();
    unsigned chats = empty_chats();
    assert(esp_openclaw_reader_creation_begin(chats - 1) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    esp_openclaw_reader_creation_snapshot_t creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(!creation.can_create && strcmp(creation.agent.id, "kitsune") == 0);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_ERR_INVALID_STATE);
    // Write approval reconnects, then a fresh roster reattests the captured agent.
    request_messaging(); approve_response(approved); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(103); step();
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW); assert(!creation.can_create);
    respond("{\"agents\":[{\"id\":\"kitsune\",\"name\":\"Kitsune\"}]}"); step();
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW); assert(creation.can_create);
    assert(esp_openclaw_reader_creation_submit(creation.revision - 1) == ESP_ERR_INVALID_STATE);
    query_result = ESP_ERR_NO_MEM; before = queries;
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK); step(); step();
    assert(queries == before + 1 && strcmp(last_method, "sessions.create") == 0);
    query_result = ESP_OK;
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_FAILED);
    assert(!creation.can_create && !creation.can_open);

    chats = empty_chats(); assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_ERR_INVALID_STATE);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_CREATING);
    esp_openclaw_reader_creation_close(creation.revision); step();
    assert(strcmp(last_method, "sessions.create") == 0);
    params = cJSON_Parse(last_params); assert(params != NULL && cJSON_GetArraySize(params) == 2);
    assert(strcmp(cJSON_GetObjectItem(params, "agentId")->valuestring, "kitsune") == 0);
    assert(strlen(cJSON_GetObjectItem(params, "idempotencyKey")->valuestring) == 32);
    cJSON_Delete(params);
    assert(esp_openclaw_reader_creation_begin(chats) == ESP_ERR_INVALID_STATE);
    const char *created = "{\"ok\":true,\"key\":\"agent:kitsune:chat:server-generated\",\"sessionId\":\"new-session\",\"runStarted\":false}";
    // The response arrives before the loss. Preserve the confirmed outcome.
    respond(created); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST); step();
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_CREATED); assert(!creation.can_open);
    before = queries; step(); assert(queries == before);
    connected(104); step();
    respond("{\"agents\":[{\"id\":\"kitsune\",\"name\":\"Kitsune\"}]}"); step();
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_CREATED); assert(creation.can_open);
    assert(esp_openclaw_reader_creation_open(creation.revision - 1) == ESP_ERR_INVALID_STATE);
    assert(esp_openclaw_reader_creation_open(creation.revision) == ESP_OK); step();
    assert(strcmp(last_method, "sessions.preview") == 0);
    assert(strstr(last_params, "agent:kitsune:chat:server-generated") != NULL);
    respond("{\"previews\":[{\"key\":\"agent:kitsune:chat:server-generated\",\"status\":\"empty\",\"items\":[]}]}"); step();
    esp_openclaw_reader_conversations_t *created_view = malloc(sizeof(*created_view)); assert(created_view != NULL);
    esp_openclaw_reader_conversations_copy(created_view);
    assert(created_view->state == ESP_OPENCLAW_READER_READY && created_view->page.count == 1);
    assert(strcmp(created_view->page.sessions[0].key, "agent:kitsune:chat:server-generated") == 0);
    assert(esp_openclaw_reader_reply_begin(ESP_OPENCLAW_READER_REPLY_CONTINUE, created_view->preview_revision) == ESP_OK); step();
    assert(strcmp(last_method, "chat.history") == 0);
    assert(strstr(last_params, "agent:kitsune:chat:server-generated") != NULL);
    free(created_view);
    chat_reply(NULL); step(); reply = reply_state(ESP_OPENCLAW_READER_REPLY_FAILED); esp_openclaw_reader_reply_close(reply.revision);

    // A selection change after confirmation, but before queue admission, sends nothing.
    chats = empty_chats(); assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK);
    esp_openclaw_reader_conversations_close(); before = queries; step();
    creation_state(ESP_OPENCLAW_READER_CREATION_FAILED); assert(queries == before);

    // Once admitted, loss is unknown, including a late success after the loss.
    chats = empty_chats(); assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK); step();
    before = queries;
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_CONNECTION_LOST); step();
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_UNKNOWN);
    assert(!creation.can_create && !creation.can_open);
    respond(created); step(); creation_state(ESP_OPENCLAW_READER_CREATION_UNKNOWN); assert(queries == before);
    connected(105); step(); respond("{\"agents\":[]}"); step();
    // Explicit validation rejection is safe to review again; missing metadata
    // and transport failures still cannot prove that the write never committed.
    chats = empty_chats(); assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK); step();
    assert(response != NULL);
    esp_openclaw_node_gateway_result_t denied = {.ok = false, .error_code = "FORBIDDEN"};
    response(&client, &denied, response_context); response = NULL; response_context = NULL; step();
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_FAILED);
    assert(!creation.can_create && !creation.can_open);
    // A deadline also keeps the outcome unknown; it never replays the write.
    chats = empty_chats(); assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK); step();
    now += 15000000; step(); creation_state(ESP_OPENCLAW_READER_CREATION_CREATING);
    now += 15000000; before = queries; step();
    creation_state(ESP_OPENCLAW_READER_CREATION_UNKNOWN); assert(queries == before);
    respond(created); disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    creation_state(ESP_OPENCLAW_READER_CREATION_UNKNOWN);
    connected(106); step(); respond("{\"agents\":[]}"); step();
    chats = empty_chats(); assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK); step();
    // An invalid routing response cannot be opened or retried as a known failure.
    respond("{\"ok\":true,\"key\":\"agent:other:main\",\"sessionId\":\"s\",\"runStarted\":false}"); step();
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_UNKNOWN);
    assert(esp_openclaw_reader_creation_open(creation.revision) == ESP_ERR_INVALID_STATE);
    chats = empty_chats(); assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK); step(); respond(created); step();
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_CREATED);
    node_connected(24);
    assert(esp_openclaw_reader_creation_open(creation.revision) == ESP_ERR_INVALID_STATE);
    step(); creation_state(ESP_OPENCLAW_READER_CREATION_CREATED);
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(107); step(); respond("{\"agents\":[]}"); step();
    request_messaging(); approve_response(approved); step();
    disconnected(ESP_OPENCLAW_NODE_DISCONNECTED_REASON_REQUESTED); step();
    connected(108); step(); respond("{\"agents\":[]}"); step();
    chats = empty_chats(); assert(esp_openclaw_reader_creation_begin(chats) == ESP_OK);
    creation = creation_state(ESP_OPENCLAW_READER_CREATION_REVIEW);
    assert(esp_openclaw_reader_creation_submit(creation.revision) == ESP_OK);
    before = queries; node_connected(25); step();
    creation_state(ESP_OPENCLAW_READER_CREATION_FAILED); assert(queries == before);
    puts("Dial reader: creation, reviewed replies, approval, handoff, loss and stale-connection cases passed");
    return 0;
}
