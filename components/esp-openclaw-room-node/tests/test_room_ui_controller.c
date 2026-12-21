#include "nvs.h"
#include <assert.h>
#include "room_live_talk.h"
#include "room_tab5_fonts.h"
#include "openclaw_preferences.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "room_board.h"
#include "room_canvas.h"
#include "room_diagnostics.h"
#include "room_face.h"
#include "room_lobster.h"
#include "room_ui_controller.h"
#include "openclaw_reading.h"
#include "openclaw_density.h"
#include "esp_openclaw_node_wifi.h"
#include "room_canvas_internal.h"

static lv_display_t *display;
static uint8_t *frame, *draw_buffer;
static int width, height, brightness, display_depth, critical_depth;
static int64_t now_us = 1000000;
static bool deny_display, canvas_active, fail_brightness;
static room_canvas_retained_kind_t retained_kind;
static esp_openclaw_node_command_handler_t face_gesture;
static unsigned toggles, holds;
static unsigned talk_starts, talk_stops, display_flushes;
static uint64_t talk_recipient;
static esp_openclaw_node_wifi_status_t wifi_status = {.connected = true};
static unsigned wifi_reads;
static esp_openclaw_setup_runtime_snapshot_t setup_snapshot = {.can_open = true};
static unsigned setup_opens, setup_cancels, setup_actions;
static uint64_t setup_request, cancelled_request, action_request, action_generation, action_peer;
static esp_openclaw_setup_local_action_t setup_action;
static esp_err_t setup_result;
/* Runtime is the already-proven SDK boundary here: record adapter calls and
 * supply copied owner snapshots, without implementing any session policy. */
esp_err_t esp_openclaw_setup_runtime_open(esp_openclaw_setup_runtime_handle_t runtime, uint64_t *request)
{
    assert(runtime && display_depth > 0 && !critical_depth);
    ++setup_opens;
    if (setup_result == ESP_OK) *request = ++setup_request;
    return setup_result;
}
esp_err_t esp_openclaw_setup_runtime_cancel(esp_openclaw_setup_runtime_handle_t runtime, uint64_t request)
{
    assert(runtime && request && display_depth > 0 && !critical_depth);
    ++setup_cancels;
    cancelled_request = request;
    return ESP_OK;
}
esp_err_t esp_openclaw_setup_runtime_action(esp_openclaw_setup_runtime_handle_t runtime,
    uint64_t request, uint64_t generation, uint64_t peer, esp_openclaw_setup_local_action_t action)
{
    assert(runtime && display_depth > 0 && !critical_depth);
    ++setup_actions;
    action_request = request; action_generation = generation; action_peer = peer; setup_action = action;
    return setup_result;
}
bool esp_openclaw_setup_runtime_snapshot(esp_openclaw_setup_runtime_handle_t runtime,
    esp_openclaw_setup_runtime_snapshot_t *snapshot)
{
    assert(runtime && display_depth > 0 && !critical_depth);
    *snapshot = setup_snapshot;
    return true;
}
void esp_openclaw_node_wifi_get_status(esp_openclaw_node_wifi_status_t *status)
{
    assert(critical_depth == 0);
    ++wifi_reads;
    *status = wifi_status;
}
static unsigned agent_requests, agent_selections, selected_revision;
static char selected_agent[65];
static void select_agent(const char *id, unsigned revision)
{
    ++agent_selections;
    snprintf(selected_agent, sizeof(selected_agent), "%s", id);
    selected_revision = revision;
}
static unsigned conversation_requests, conversation_revision, conversation_generation;
static room_ui_conversation_action_t conversation_action;
static char conversation_agent[65];
static size_t conversation_value;
static unsigned reader_epoch = 1;
bool room_conversations_resume_current(unsigned epoch)
{
    /* The owner epoch is lock-free, including checks from pointer callbacks. */
    assert(critical_depth == 0);
    return epoch == reader_epoch;
}
static void request_conversation(room_ui_conversation_action_t action, const char *id,
    unsigned revision, size_t value, unsigned generation)
{
    ++conversation_requests;
    conversation_action = action;
    conversation_revision = revision;
    conversation_value = value;
    conversation_generation = generation;
    snprintf(conversation_agent, sizeof(conversation_agent), "%s", id);
}
static bool agent_open;
static size_t agent_offset;
static void request_agents(bool open, size_t offset)
{ ++agent_requests; agent_open = open; agent_offset = offset; }
static unsigned device_requests, device_generation;
static bool device_open;
static void request_devices(bool open, unsigned generation)
{
    assert(critical_depth == 0);
    ++device_requests;
    device_open = open;
    device_generation = generation;
}
static lv_indev_t *touchscreen;
static lv_indev_state_t touch_state;
static lv_point_t touch_point;
static lv_obj_t *modal;
static lv_obj_t *watch_menu_button, *watch_agent_button, *watch_continue_button, *watch_voice_button, *watch_discard_button, *watch_send_button, *watch_review_body;
static room_canvas_action_handler_t canvas_action;
struct ui_timer { esp_timer_create_args_t args; bool active; };
static struct ui_timer timers[4];
static unsigned timer_count;

void ui_enter_critical(portMUX_TYPE *lock) { (void)lock; ++critical_depth; }
void ui_exit_critical(portMUX_TYPE *lock) { (void)lock; assert(critical_depth-- > 0); }
size_t strlcpy(char *dest, const char *source, size_t capacity)
{
    size_t length = strlen(source);
    if (capacity) {
        size_t copy = length < capacity - 1 ? length : capacity - 1;
        memcpy(dest, source, copy);
        dest[copy] = '\0';
    }
    return length;
}
esp_err_t esp_timer_create(const esp_timer_create_args_t *args, esp_timer_handle_t *timer)
{
    assert(timer_count < sizeof(timers) / sizeof(*timers));
    *timer = &timers[timer_count++];
    (*timer)->args = *args;
    return ESP_OK;
}
esp_err_t esp_timer_stop(esp_timer_handle_t timer) { timer->active = false; return ESP_OK; }
esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t us)
{ assert(us > 0); timer->active = true; return ESP_OK; }
int64_t esp_timer_get_time(void) { return now_us; }

static void fire_timer(const char *name)
{
    for (unsigned i = 0; i < timer_count; ++i) {
        if (timers[i].active && strcmp(timers[i].args.name, name) == 0) {
            timers[i].active = false;
            timers[i].args.callback(timers[i].args.arg);
            return;
        }
    }
    assert(!"expected active timer");
}

esp_err_t esp_openclaw_node_register_command(esp_openclaw_node_handle_t node,
                                            const esp_openclaw_node_command_t *command)
{
    assert(node && command);
    if (strcmp(command->name, "face.gesture") == 0) face_gesture = command->handler;
    return ESP_OK;
}
void room_canvas_set_action_handler(room_canvas_action_handler_t handler) { canvas_action = handler; }
bool room_canvas_is_active(void) { return canvas_active; }
void room_canvas_get_diagnostics(room_canvas_diagnostics_snapshot_t *snapshot)
{
    *snapshot = (room_canvas_diagnostics_snapshot_t){.active = canvas_active, .retained_kind = retained_kind};
}
esp_err_t room_canvas_hide(char **payload, esp_openclaw_node_error_t *error)
{
    (void)error;
    canvas_active = false;
    *payload = NULL;
    canvas_action(ROOM_CANVAS_ACTION_RENDER_CHANGED, 0);
    return ESP_OK;
}
void room_canvas_view_toggle(void)
{
    ++toggles;
    if (retained_kind != ROOM_CANVAS_RETAINED_NONE) {
        canvas_active = !canvas_active;
        canvas_action(ROOM_CANVAS_ACTION_RENDER_CHANGED, 0);
    } else canvas_action(ROOM_CANVAS_ACTION_REQUEST_FACE_HINT, 10000);
}
bool room_diagnostics_is_open(void) { return modal != NULL; }
esp_err_t room_diagnostics_open(void)
{
    ++holds;
    modal = lv_obj_create(lv_layer_top());
    lv_obj_set_size(modal, width, height);
    room_ui_set_diagnostics_open(true);
    return ESP_OK;
}
esp_err_t room_diagnostics_close(void)
{
    lv_obj_delete(modal);
    modal = NULL;
    room_ui_set_diagnostics_open(false);
    return ESP_OK;
}

static void flush(lv_display_t *target, const lv_area_t *area, uint8_t *pixels)
{
    ++display_flushes;
    int row_bytes = lv_area_get_width(area) * 4;
    for (int y = area->y1; y <= area->y2; ++y) {
        memcpy(frame + ((size_t)y * width + area->x1) * 4,
            pixels + (size_t)(y - area->y1) * row_bytes, row_bytes);
    }
    lv_display_flush_ready(target);
}
static lv_display_t *start_display(void *ctx) { (void)ctx; return display; }
static bool lock_display(void *ctx, uint32_t ms)
{
    (void)ctx; (void)ms;
    assert(critical_depth == 0);
    if (deny_display) return false;
    ++display_depth;
    return true;
}
static void unlock_display(void *ctx) { (void)ctx; assert(display_depth-- > 0); }
static esp_err_t set_brightness(void *ctx, int value)
{
    (void)ctx;
    assert(critical_depth == 0 && value >= 0 && value <= 100);
    if (fail_brightness) return ESP_ERR_TIMEOUT;
    brightness = value;
    return ESP_OK;
}
static esp_err_t open_audio(void *ctx, esp_openclaw_room_audio_handles_t *handles)
{ (void)ctx; (void)handles; return ESP_OK; }

static lv_obj_t *find_text(lv_obj_t *parent, const char *text)
{
    if (lv_obj_check_type(parent, &lv_label_class) &&
        strcmp(lv_label_get_text(parent), text) == 0) return parent;
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *found = find_text(lv_obj_get_child(parent, i), text);
        if (found) return found;
    }
    return NULL;
}
static bool visible_text(const char *text)
{
    lv_obj_update_layout(lv_screen_active());
    lv_obj_t *label = find_text(lv_screen_active(), text);
    return label && lv_obj_is_visible(label);
}
static lv_obj_t *find_text_prefix(lv_obj_t *parent, const char *prefix)
{
    if (lv_obj_check_type(parent, &lv_label_class) &&
        strncmp(lv_label_get_text(parent), prefix, strlen(prefix)) == 0) return parent;
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *found = find_text_prefix(lv_obj_get_child(parent, i), prefix);
        if (found) return found;
    }
    return NULL;
}
static lv_obj_t *find_visible_text(lv_obj_t *parent, const char *text)
{
    if (!lv_obj_is_visible(parent)) return NULL;
    if (lv_obj_check_type(parent, &lv_label_class) &&
        strcmp(lv_label_get_text(parent), text) == 0) return parent;
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *found = find_visible_text(lv_obj_get_child(parent, i), text);
        if (found != NULL) return found;
    }
    return NULL;
}
static lv_obj_t *find_visible_fragment(lv_obj_t *parent, const char *text)
{
    if (!lv_obj_is_visible(parent)) return NULL;
    if (lv_obj_check_type(parent, &lv_label_class) && strstr(lv_label_get_text(parent), text)) return parent;
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *found = find_visible_fragment(lv_obj_get_child(parent, i), text);
        if (found) return found;
    }
    return NULL;
}
static bool visible_watch_text(const char *text)
{
    lv_obj_update_layout(lv_layer_top());
    return find_visible_text(lv_layer_top(), text) != NULL;
}
static void talk_action(bool start, uint64_t recipient_revision)
{
    talk_recipient = recipient_revision;
    if (start) ++talk_starts;
    else ++talk_stops;
}

static void read_touch(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->state = touch_state;
    data->point = touch_point;
}

static void touch_talk(lv_obj_t *button, bool pressed)
{
    assert(button != NULL);
    if (touchscreen == NULL) {
        touchscreen = lv_indev_create();
        lv_indev_set_type(touchscreen, LV_INDEV_TYPE_POINTER);
        lv_indev_set_mode(touchscreen, LV_INDEV_MODE_EVENT);
        lv_indev_set_read_cb(touchscreen, read_touch);
    }
    lv_obj_update_layout(lv_layer_top());
    lv_area_t bounds;
    lv_obj_get_coords(button, &bounds);
    touch_point = (lv_point_t){(bounds.x1 + bounds.x2) / 2, (bounds.y1 + bounds.y2) / 2};
    touch_state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    lv_indev_read(touchscreen);
    lv_tick_inc(40);
}

static void click_talk(lv_obj_t *button)
{
    touch_talk(button, true);
    touch_talk(button, false);
}

static void check_talk_control(bool watch)
{
    if (watch) assert(room_ui_watch_menu("call") == ESP_OK);
    room_ui_set(ROOM_UI_LISTENING, NULL);
    room_ui_facts_t facts = {.talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_refresh();
    lv_obj_update_layout(lv_layer_top());
    lv_obj_t *label = find_text(lv_layer_top(), watch ? "Start call" : "Start Talk");
    assert(label && lv_obj_is_visible(label));
    lv_obj_t *button = lv_obj_get_parent(label);
    lv_obj_update_layout(lv_layer_top());
    lv_area_t bounds;
    lv_obj_get_coords(button, &bounds);
    assert(bounds.x1 >= 0 && bounds.y1 >= 0 && bounds.x2 < width && bounds.y2 < height);
    unsigned old_toggles = toggles, old_holds = holds;
    click_talk(button);
    assert(talk_starts == 1 && talk_stops == 0);
    assert(toggles == old_toggles && holds == old_holds);
    for (int active = ROOM_UI_TALK_CONNECTING; active <= ROOM_UI_TALK_ACTIVE; ++active) {
        facts.talk = active;
        room_ui_store_facts(&facts);
        room_ui_refresh();
        assert(find_text(button, watch ? "End call" : "Stop Talk"));
        click_talk(button);
    }
    assert(talk_stops == 2);
    facts.talk = ROOM_UI_TALK_STOPPING;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    assert(lv_obj_has_state(button, LV_STATE_DISABLED));
    lv_obj_send_event(button, LV_EVENT_SHORT_CLICKED, NULL);
    assert(talk_stops == 2);
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    if (watch) assert(room_ui_watch_menu("home") == ESP_OK);
    canvas_active = true;
    room_ui_refresh();
    assert(lv_obj_is_visible(button) == !watch);
    room_diagnostics_open();
    assert(!lv_obj_is_visible(button));
    lv_obj_send_event(button, LV_EVENT_SHORT_CLICKED, NULL);
    assert(talk_starts == 1);
    room_diagnostics_close();
    canvas_active = false;
    if (watch) assert(room_ui_watch_menu("call") == ESP_OK);
    facts.talk = ROOM_UI_TALK_UNAVAILABLE;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    assert(lv_obj_has_state(button, LV_STATE_DISABLED));
    lv_obj_send_event(button, LV_EVENT_SHORT_CLICKED, NULL);
    assert(talk_starts == 1 && talk_stops == 2);

    // A held Start press cannot become Stop when another source starts Talk.
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    touch_talk(button, true);
    facts.talk = ROOM_UI_TALK_CONNECTING;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    touch_talk(button, false);
    assert(talk_starts == 1 && talk_stops == 2);

    // Ending the call cannot turn a held Stop press into a new Start either.
    touch_talk(button, true);
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    touch_talk(button, false);
    assert(talk_starts == 1 && talk_stops == 2);

    // Connection completion keeps the same Stop intent valid.
    facts.talk = ROOM_UI_TALK_CONNECTING;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    touch_talk(button, true);
    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    touch_talk(button, false);
    assert(talk_starts == 1 && talk_stops == 3);

    // Reverting to the original label does not revive an invalidated gesture.
    touch_talk(button, true);
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts);
    touch_talk(button, false);
    assert(talk_starts == 1 && talk_stops == 3);
    click_talk(button);
    assert(talk_starts == 1 && talk_stops == 4);

    // A stale painting cannot lend its press to a newly available action.
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    touch_talk(button, true);
    room_ui_refresh();
    touch_talk(button, false);
    assert(talk_starts == 1 && talk_stops == 4);
    click_talk(button);
    assert(talk_starts == 2 && talk_stops == 4);

    touch_talk(button, true);
    room_diagnostics_open();
    room_diagnostics_close();
    touch_talk(button, false);
    assert(talk_starts == 2 && talk_stops == 4);

    facts = (room_ui_facts_t){0};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    if (watch) {
        assert(room_ui_watch_menu("home") == ESP_OK);
        fire_timer("text_hint");
    }
}

static void check_dark_talk_control(bool watch)
{
    if (room_board_config()->display.idle_brightness != 0) return;
    if (watch) assert(room_ui_watch_menu("call") == ESP_OK);
    room_ui_facts_t facts = {.talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_refresh();
    lv_obj_t *button = lv_obj_get_parent(find_text(lv_layer_top(), watch ? "Start call" : "Start Talk"));
    unsigned starts = talk_starts;
    room_canvas_retained_kind_t previous_kind = retained_kind;
    retained_kind = ROOM_CANVAS_RETAINED_IMAGE;
    if (watch) assert(room_ui_apply_display_brightness(0) == ESP_OK);
    assert(brightness == 0);
    click_talk(button);
    assert(talk_starts == starts && !canvas_active && brightness > 0);
    click_talk(button);
    assert(talk_starts == starts + 1);

    room_ui_set(ROOM_UI_IDLE, NULL);
    if (watch) assert(room_ui_apply_display_brightness(0) == ESP_OK);
    else if (brightness != 0) fire_timer("text_hint");
    assert(brightness == 0);
    touch_talk(button, true);
    room_ui_show_face_hint(10000);
    touch_talk(button, false);
    assert(talk_starts == starts + 1 && !canvas_active);

    facts = (room_ui_facts_t){0};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    if (watch) assert(room_ui_apply_display_brightness(0) == ESP_OK);
    else if (brightness != 0) fire_timer("text_hint");
    retained_kind = previous_kind;
    if (watch) {
        assert(room_ui_watch_menu("home") == ESP_OK);
        fire_timer("text_hint");
    }
}
static unsigned check_home_tree(lv_obj_t *parent)
{
    unsigned count = 1;
    assert(lv_obj_has_flag(parent, LV_OBJ_FLAG_SCROLLABLE) == (parent == watch_review_body));
    if (parent == watch_review_body || parent == watch_menu_button || parent == watch_agent_button || parent == watch_continue_button ||
        parent == watch_voice_button || parent == watch_discard_button || parent == watch_send_button)
        assert(lv_obj_has_flag(parent, LV_OBJ_FLAG_CLICKABLE));
    else assert(!lv_obj_has_flag(parent, LV_OBJ_FLAG_CLICKABLE));
    lv_area_t area;
    lv_obj_get_coords(parent, &area);
    assert(area.x1 >= 0 && area.y1 >= 0 && area.x2 < width && area.y2 < height);
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i)
        count += check_home_tree(lv_obj_get_child(parent, i));
    return count;
}
static void write_frame(const char *path)
{
    lv_refr_now(display);
    if (!path) return;
    FILE *out = fopen(path, "wb");
    assert(out);
    fprintf(out, "P6\n%d %d\n255\n", width, height);
    for (int i = 0; i < width * height; ++i) {
        uint8_t rgb[] = {frame[i * 4 + 2], frame[i * 4 + 1], frame[i * 4]};
        assert(fwrite(rgb, sizeof(rgb), 1, out) == 1);
    }
    assert(fclose(out) == 0);
}

static void snapshot_content(const char *path, bool mascot)
{
    lv_refr_now(display);
    unsigned red = 0, light = 0;
    for (int i = 0; i < width * height; ++i) {
        uint8_t *p = frame + i * 4;
        red += p[2] > 140 && p[2] > p[1] * 2;
        light += p[0] > 150 && p[1] > 150 && p[2] > 150;
    }
    assert(light > 500 && (!mascot || red > 2000));
    write_frame(path);
}

static void snapshot(const char *path) { snapshot_content(path, true); }

static void check_watch_repaint(void)
{
    lv_obj_t *parent = lv_obj_create(lv_screen_active());
    lv_obj_set_size(parent, width, height);
    assert(room_lobster_create(parent) == ESP_OK);
    room_lobster_pose_t pose = {
        .eye_open_pct = 100, .eye_width_pct = 100, .smile = 24,
        .voice_active = true, .attentive = true,
    };
    room_lobster_update(&pose);
    lv_refr_now(display);
    unsigned previous = display_flushes;
    pose.time_ms = 500;
    room_lobster_update(&pose);
    lv_refr_now(display);
    assert(display_flushes == previous);

    pose.eye_open_pct = 20;
    room_lobster_update(&pose);
    lv_refr_now(display);
    assert(display_flushes > previous);
    previous = display_flushes;
    pose.voice_active = false;
    room_lobster_update(&pose);
    lv_refr_now(display);
    assert(display_flushes > previous);
    lv_obj_delete(parent);
}

static void check_watch_home(const char *path)
{
    wifi_status = (esp_openclaw_node_wifi_status_t){.connected = true,
        .has_saved_network = true, .ssid = "Studio Wi-Fi", .ap_info_valid = true, .rssi = -55};
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(visible_watch_text("Choose agent") && !visible_watch_text("Start Talk"));
    lv_obj_t *title = find_text(lv_layer_top(), "Ready when you are");
    watch_menu_button = lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_BARS));
    watch_agent_button = lv_obj_get_parent(find_text(lv_layer_top(), "Automatic"));
    watch_continue_button = lv_obj_get_parent(find_text(lv_layer_top(), "Choose agent"));
    watch_voice_button = lv_obj_get_parent(find_text(lv_layer_top(), "Hold to record"));
    watch_discard_button = lv_obj_get_parent(find_text(lv_layer_top(), "Discard"));
    watch_send_button = lv_obj_get_parent(find_text(lv_layer_top(), "Edit / Review"));
    lv_obj_t *review = lv_obj_get_parent(find_text(lv_layer_top(), "Text draft"));
    for (unsigned i = 0; i < lv_obj_get_child_count(review); ++i) {
        lv_obj_t *child = lv_obj_get_child(review, i);
        if (lv_obj_has_flag(child, LV_OBJ_FLAG_SCROLLABLE)) {
            assert(watch_review_body == NULL);
            watch_review_body = child;
        }
    }
    assert(watch_review_body != NULL);
    assert(title && lv_obj_is_visible(title));
    assert(room_face_is_visible());
    lv_obj_update_layout(lv_layer_top());
    unsigned objects = check_home_tree(lv_obj_get_parent(title));
    lv_area_t title_area, action_area;
    lv_obj_get_coords(title, &title_area);
    lv_obj_t *button = watch_continue_button;
    lv_obj_get_coords(button, &action_area);
    assert(title_area.y1 >= 312 && title_area.y2 < action_area.y1);
    assert(action_area.x1 >= 24 && action_area.x2 < width - 24);
    assert(action_area.y1 >= 376 && action_area.y2 < height - 16);
    snapshot(path);
    assert(visible_watch_text("Automatic"));
    lv_area_t agent_area, menu_area;
    lv_obj_get_coords(watch_agent_button, &agent_area);
    lv_obj_get_coords(watch_menu_button, &menu_area);
    assert(lv_area_get_height(&agent_area) == 44 && lv_area_get_height(&menu_area) == 44);
    assert(agent_area.y1 == 39 && agent_area.y2 < 100 && agent_area.x2 < menu_area.x1);
    int left = width, right = 0, top = height, bottom = 0;
    for (int y = 0; y < 300; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint8_t *pixel = frame + (y * width + x) * 4;
            if (pixel[2] <= 140 || pixel[2] <= pixel[1] * 2) continue;
            left = x < left ? x : left; right = x > right ? x : right;
            top = y < top ? y : top; bottom = y > bottom ? y : bottom;
        }
    }
    // The mascot must leave the status/header and the Home headline clear.
    assert(right - left >= 100 && right - left < 174);
    assert(top >= 100 && bottom < 296 && left >= 96 && right < width - 96);

    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_SPEAKING, NULL);
    button = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call"));
    assert(!lv_obj_is_visible(watch_agent_button));
    assert(find_text(lv_layer_top(), "Conversation live"));
    assert(!find_text(lv_layer_top(), "Speaking"));
    canvas_active = true;
    room_ui_refresh();
    assert(!lv_obj_is_visible(title));
    lv_obj_update_layout(lv_layer_top());
    lv_obj_get_coords(button, &action_area);
    assert(action_area.y1 == 14 && lv_area_get_height(&action_area) == 44);
    canvas_active = false;
    room_ui_refresh();
    assert(lv_obj_is_visible(title));
    lv_obj_update_layout(lv_layer_top());
    lv_obj_get_coords(button, &action_area);
    assert(action_area.y1 == 376);
    room_diagnostics_open();
    assert(!lv_obj_is_visible(title));
    room_diagnostics_close();
    assert(lv_obj_is_visible(title));

    facts.gateway = ROOM_UI_GATEWAY_NO_SESSION;
    facts.talk = ROOM_UI_TALK_NO_SESSION;
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_SETUP, "USB console: gateway setup-code");
    assert(find_text(lv_layer_top(), "Let's get connected"));
    assert(room_face_is_visible());
    room_ui_set(ROOM_UI_SETUP, "USB console:\nwifi set + setup-code");
    lv_obj_t *setup = find_text(lv_layer_top(), "USB console: wifi set + setup-code");
    assert(setup);
    lv_obj_update_layout(lv_layer_top());
    lv_area_t setup_area;
    lv_obj_get_coords(setup, &setup_area);
    assert(setup_area.y2 < action_area.y1);
    char detail[] = "A long error that must fit within the watch";
    room_ui_set(ROOM_UI_ERROR, detail);
    assert(room_face_is_visible());
    memset(detail, 'x', strlen(detail));
    assert(find_text(lv_layer_top(), "A long error that must fit within the watch"));
    for (int i = 0; i < 100; ++i) room_ui_refresh();
    assert(check_home_tree(lv_obj_get_parent(title)) == objects);
    room_ui_set(ROOM_UI_IDLE, NULL);
}

static void expire_watch_hint(void)
{
    now_us += 11000000;
    lv_tick_inc(11000);
    lv_timer_handler();
    lv_timer_handler();
    fire_timer("text_hint");
    assert(brightness == 0);
}

static unsigned watch_status_pixels(int left, int right)
{
    lv_refr_now(display);
    unsigned count = 0;
    for (int y = 10; y < 32; ++y)
        for (int x = left; x < right; ++x) {
            const uint8_t *pixel = frame + (y * width + x) * 4;
            count += pixel[2] == 0xbf && pixel[1] == 0xe5 && pixel[0] == 0xd9;
        }
    return count;
}

static void status_tick(void)
{
    now_us += 1100000;
    lv_tick_inc(1100);
    lv_timer_handler();
}

static void check_watch_status(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    wifi_status = (esp_openclaw_node_wifi_status_t){
        .connected = true, .ap_info_valid = true, .rssi = -85,
    };
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("home") == ESP_OK);
    unsigned weak = watch_status_pixels(248, 275);
    unsigned reads = wifi_reads;
    for (int i = 0; i < 10; ++i) room_ui_refresh();
    assert(wifi_reads == reads);
    wifi_status.rssi = -50;
    status_tick();
    unsigned strong = watch_status_pixels(248, 275);
    assert(wifi_reads > reads && strong > weak);
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-status-online.ppm", path);
        write_frame(output);
    }
    wifi_status.ap_info_valid = false;
    status_tick();
    assert(watch_status_pixels(248, 275) < weak);
    assert(watch_status_pixels(284, 307) > 0);
    facts.gateway = ROOM_UI_GATEWAY_OFFLINE;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    assert(watch_status_pixels(284, 307) == 0);

    assert(room_ui_apply_display_brightness(0) == ESP_OK && brightness == 0);
    reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads);
    fail_brightness = true;
    assert(room_ui_apply_display_brightness(60) == ESP_ERR_TIMEOUT);
    status_tick();
    assert(wifi_reads == reads);
    fail_brightness = false;
    wifi_status.ap_info_valid = true;
    assert(room_ui_apply_display_brightness(60) == ESP_OK);
    assert(wifi_reads > reads && watch_status_pixels(248, 275) == strong);
    assert(room_ui_watch_menu("settings") == ESP_OK);
    reads = wifi_reads;
    wifi_status.rssi = -85;
    status_tick();
    assert(wifi_reads == reads + 1 && watch_status_pixels(248, 275) == weak);
    facts.gateway = ROOM_UI_GATEWAY_CONNECTED;
    room_ui_store_facts(&facts); room_ui_refresh();
    assert(watch_status_pixels(284, 307) > 0);
    assert(room_ui_watch_menu("menu") == ESP_OK);
    assert(watch_status_pixels(248, 275) == weak);
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-status-menu.ppm", path);
        write_frame(output);
    }
    assert(room_ui_camera_indicator_begin() == ESP_OK);
    reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads && watch_status_pixels(248, 275) == 0);
    room_ui_camera_indicator_end();
    assert(watch_status_pixels(248, 275) == weak);
    assert(room_diagnostics_open() == ESP_OK);
    reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads && watch_status_pixels(248, 275) == 0);
    room_diagnostics_close();
    assert(watch_status_pixels(248, 275) == weak);
    assert(room_ui_watch_menu("agents") == ESP_OK);
    reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads + 1 && watch_status_pixels(248, 275) == weak);
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(wifi_reads > reads);
    wifi_status = (esp_openclaw_node_wifi_status_t){.connected = true};
    expire_watch_hint();
    puts("watch status: system-page signal, independent link, sleep and hidden-page polling passed");
}

static void check_watch_navigation(const char *path)
{
    wifi_status = (esp_openclaw_node_wifi_status_t){.connected = true, .has_saved_network = true, .ssid = "Studio Wi-Fi"};
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(brightness == 0);
    click_talk(watch_menu_button);
    assert(!canvas_active && brightness > 0);
    assert(!lv_obj_is_visible(find_text(lv_layer_top(), "Menu")));
    click_talk(watch_menu_button);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Menu")));
    assert(!room_face_is_visible() && brightness == ROOM_CANVAS_ACTIVE_BRIGHTNESS);
    room_ui_show_face_hint(1000);
    assert(!room_face_is_visible() && brightness == ROOM_CANVAS_ACTIVE_BRIGHTNESS);
    assert(!canvas_active);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_SETTINGS "  Settings")));
    lv_obj_t *connection = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_WIFI "  Connection"));
    click_talk(connection);
    assert(find_visible_fragment(lv_layer_top(), "Wi-Fi connected"));
    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_SPEAKING, NULL);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Talk: Active")));
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-call-navigation.ppm", path); write_frame(output); }
    lv_obj_t *return_label = find_visible_text(lv_layer_top(), "Return to call");
    assert(return_label != NULL && !visible_watch_text("Stop Talk") && !room_face_is_visible());
    unsigned stopped = talk_stops;
    click_talk(lv_obj_get_parent(return_label));
    assert(talk_stops == stopped && visible_watch_text("Live call"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "End call")));
    assert(talk_stops == stopped + 1);
    assert(room_ui_watch_menu("settings") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_WIFI "  Connection")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Settings")));
    assert(visible_watch_text("Settings"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Menu")));
    lv_obj_t *home_button = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Home"));
    click_talk(home_button);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Conversation live")));
    assert(room_face_is_visible());
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(brightness == 40); // A call ending must not cancel the Home wake period.
    room_ui_set(ROOM_UI_SPEAKING, NULL);
    click_talk(watch_menu_button);
    lv_obj_t *settings_entry = lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_SETTINGS "  Settings"));
    lv_obj_scroll_to_view(settings_entry, LV_ANIM_OFF);
    click_talk(settings_entry);
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_SETTINGS "  Device status")));
    assert(room_diagnostics_is_open());
    room_diagnostics_close();
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Settings")));
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LEFT " Menu")));
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Canvas")));
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "No card yet\n\nAsk your assistant to show\na card on this watch.")));
    click_talk(home_button);
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("invalid") == ESP_ERR_INVALID_ARG);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Ready when you are")));
    assert(room_ui_watch_menu("connection") == ESP_OK);
    assert(find_visible_fragment(lv_layer_top(), "Wi-Fi connected"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(brightness > 0); // Returning Home is a user action, not an idle timeout.
    room_ui_refresh(); // A directory/owner update can repaint immediately afterward.
    assert(brightness > 0);
    expire_watch_hint(); // The existing idle sleep policy still resumes.
    deny_display = true;
    room_ui_show_face_hint(10000);
    deny_display = false;
    fire_timer("ui_repaint");
    assert(brightness == 40); // Display contention must defer, not discard, a wake.
    room_ui_refresh();
    assert(brightness == 40);
    expire_watch_hint();
    canvas_active = true;
    room_ui_refresh();
    assert(room_ui_watch_menu("menu") == ESP_OK);
    assert(!canvas_active && lv_obj_is_visible(find_text(lv_layer_top(), "Menu")));
    retained_kind = ROOM_CANVAS_RETAINED_IMAGE;
    brightness = 0;
    assert(room_ui_watch_menu("canvas") == ESP_OK && canvas_active);
    unsigned turns = toggles;
    assert(room_ui_watch_menu("canvas") == ESP_OK && canvas_active && toggles == turns);
    assert(room_ui_watch_menu("home") == ESP_OK);
    expire_watch_hint();
    click_talk(watch_menu_button);
    assert(!canvas_active && brightness > 0);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Ready when you are")));
    retained_kind = ROOM_CANVAS_RETAINED_NONE;
    assert(!canvas_active);
    room_ui_set(ROOM_UI_IDLE, NULL);
    puts("watch menu, live connection, Talk and empty Canvas: passed");
}

static void voice_action(room_voice_action_t action, uint32_t generation, uint64_t revision, uint64_t owner, const char *text);

static void check_watch_live_call(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    room_ui_set_voice_action_handler(voice_action);
    unsigned starts = talk_starts, stops = talk_stops;
    assert(room_ui_watch_menu("call") == ESP_OK);
    assert(visible_watch_text("Live call") && visible_watch_text("Start call"));
    assert(!room_face_is_visible());
    lv_obj_t *start = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Start call"));
    lv_obj_t *back = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Menu"));
    assert(start && back);
    assert(room_ui_apply_display_brightness(0) == ESP_OK);
    click_talk(start);
    assert(brightness > 0 && talk_starts == starts && talk_stops == stops);
    touch_talk(start, true);
    assert(room_ui_watch_menu("menu") == ESP_OK);
    touch_talk(start, false);
    assert(talk_starts == starts);
    lv_obj_t *entry = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_CALL "  Live call"));
    click_talk(entry);
    assert(visible_watch_text("Live call") && talk_starts == starts);
    assert(watch_status_pixels(284, 307) > 0);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-live-call-ready.ppm", path); write_frame(output); }
    click_talk(start);
    assert(talk_starts == starts + 1);
    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_SPEAKING, NULL);
    assert(visible_watch_text("End call") && !visible_watch_text("Return to call"));
    assert(visible_watch_text("Your call is active.\n\nYou can browse without ending it."));
    assert(watch_status_pixels(284, 307) > 0);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-live-call-active.ppm", path); write_frame(output); }
    click_talk(back);
    assert(visible_watch_text("Menu") && visible_watch_text("Return to call") && talk_stops == stops);
    click_talk(entry);
    lv_obj_t *stop = lv_obj_get_parent(find_visible_text(lv_layer_top(), "End call"));
    click_talk(stop);
    assert(talk_stops == stops + 1);
    facts.gateway = ROOM_UI_GATEWAY_OFFLINE; facts.talk = ROOM_UI_TALK_WAITING;
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_IDLE, NULL);
    assert(visible_watch_text("Talk unavailable"));
    assert(visible_watch_text("Connect to your Gateway.\n\nOpen Settings > Connection to check setup."));
    click_talk(stop);
    assert(talk_starts == starts + 1 && talk_stops == stops + 1);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-live-call-offline.ppm", path); write_frame(output); }
    openclaw_reading_set_size(OPENCLAW_READING_LARGE);
    facts.talk = ROOM_UI_TALK_UNAVAILABLE;
    room_ui_store_facts(&facts); room_ui_refresh();
    lv_obj_t *copy = find_visible_text(lv_layer_top(),
        "Live audio is unavailable.\n\nOpen device diagnostics to check the microphone and speaker.");
    assert(copy != NULL);
    lv_obj_update_layout(copy);
    lv_point_t text_size;
    lv_text_get_size(&text_size, lv_label_get_text(copy), lv_obj_get_style_text_font(copy, 0),
        0, 0, lv_obj_get_width(copy), LV_TEXT_FLAG_NONE);
    assert(text_size.y <= lv_obj_get_height(copy));
    openclaw_reading_set_size(OPENCLAW_READING_STANDARD);
    room_ui_set_voice_action_handler(NULL);
    facts.gateway = ROOM_UI_GATEWAY_CONNECTED; facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    assert(room_ui_watch_menu("home") == ESP_OK);
    puts("watch Live call: deliberate start, wake-only, stale press, browse, explicit stop and offline recovery passed");
}

static void check_watch_primary(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_conversation_context_t context = {0};
    room_ui_talk_target_t target = {.revision = 42};
    room_voice_snapshot_t voice = {.state = ROOM_VOICE_READY, .recipient_revision = 42, .owner_incarnation = 7};
    room_ui_store_conversation_context(&context);
    room_ui_store_talk_target(&target);
    room_ui_store_facts(&facts);
    room_ui_set_voice_action_handler(NULL);
    assert(room_ui_watch_menu("home") == ESP_OK);
    unsigned starts = talk_starts, stops = talk_stops, selections = agent_selections;
    lv_obj_t *primary = watch_continue_button;
    assert(visible_watch_text("Choose agent") && !visible_watch_text("Start Talk"));
    assert(room_ui_apply_display_brightness(0) == ESP_OK);
    click_talk(primary);
    assert(brightness > 0 && visible_watch_text("Automatic"));
    click_talk(primary);
    assert(visible_watch_text("Agents"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    touch_talk(primary, true);
    facts.gateway = ROOM_UI_GATEWAY_OFFLINE;
    room_ui_store_facts(&facts);
    touch_talk(primary, false);
    assert(visible_watch_text("Automatic"));
    room_ui_refresh();
    assert(visible_watch_text("Connection") && visible_watch_text("Let's reconnect"));
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-primary-offline.ppm", path); write_frame(output); }
    click_talk(primary);
    assert(find_visible_fragment(lv_layer_top(), "Wi-Fi connected"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    facts.gateway = ROOM_UI_GATEWAY_CONNECTED;
    room_ui_store_facts(&facts);
    room_ui_set_voice_action_handler(voice_action);
    room_ui_store_voice(&voice);
    room_ui_refresh();
    context.epoch = reader_epoch;
    strcpy(context.agent_name, "Kitsune");
    room_ui_store_conversation_context(&context);
    assert(visible_watch_text("Hold to record") && !lv_obj_is_visible(primary));
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-primary-record.ppm", path); write_frame(output); }
    voice.state = ROOM_VOICE_UNAVAILABLE;
    room_ui_store_voice(&voice); room_ui_refresh();
    assert(visible_watch_text("Continue conversation") && !visible_watch_text("Hold to record"));
    assert(visible_watch_text("Kitsune"));
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-primary-continue.ppm", path); write_frame(output); }
    touch_talk(primary, true);
    voice.state = ROOM_VOICE_READY;
    room_ui_store_voice(&voice);
    touch_talk(primary, false);
    assert(visible_watch_text("Automatic") && !room_ui_wants_conversations());
    room_ui_refresh();
    assert(visible_watch_text("Hold to record") && !lv_obj_is_visible(primary));
    assert(starts == talk_starts && stops == talk_stops && selections == agent_selections);
    room_ui_set_voice_action_handler(NULL);
    voice.state = ROOM_VOICE_UNAVAILABLE;
    room_ui_store_voice(&voice);
    context = (room_conversation_context_t){0};
    room_ui_store_conversation_context(&context);
    puts("watch Home primary: one action, voice/reader priority, setup, wake-only and stale fallback passed");
}

static void check_watch_content_space(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_IDLE, NULL);
    unsigned starts = talk_starts, stops = talk_stops;
    assert(room_ui_watch_menu("menu") == ESP_OK);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-content-menu.ppm", path); write_frame(output); }
    assert(!visible_watch_text("Start Talk"));
    lv_obj_t *row = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LIST "  Agents"));
    lv_obj_t *list = lv_obj_get_parent(row);
    lv_obj_update_layout(list);
    lv_area_t bounds;
    lv_obj_get_coords(list, &bounds);
    assert(bounds.y2 == 431 && lv_obj_get_height(list) >= 300);
    // A queued event targeting the old Home control must not start a call.
    lv_obj_t *talk = lv_obj_get_parent(find_text(lv_layer_top(), "Start Talk"));
    lv_obj_send_event(talk, LV_EVENT_PRESSED, NULL);
    lv_obj_send_event(talk, LV_EVENT_SHORT_CLICKED, NULL);
    assert(talk_starts == starts && talk_stops == stops);
    assert(room_ui_watch_menu("settings") == ESP_OK);
    row = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Display"));
    list = lv_obj_get_parent(row);
    lv_obj_update_layout(list); lv_obj_get_coords(list, &bounds);
    assert(bounds.y2 == 431 && !visible_watch_text("Start Talk"));
    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_SPEAKING, NULL);
    lv_obj_update_layout(list); lv_obj_get_coords(list, &bounds);
    lv_area_t call_bounds;
    lv_obj_get_coords(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call")), &call_bounds);
    assert(bounds.y2 < call_bounds.y1);
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_IDLE, NULL);
    lv_obj_update_layout(list); lv_obj_get_coords(list, &bounds);
    assert(bounds.y2 == 431 && !visible_watch_text("Start Talk"));
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-content-settings.ppm", path); write_frame(output); }
    assert(talk_starts == starts && talk_stops == stops);
    assert(room_ui_watch_menu("home") == ESP_OK);
    expire_watch_hint();
    puts("watch content space: idle menus use full height, active calls retain clearance and hidden Talk cannot fire");
}

static void check_watch_call_return(void)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_ACTIVE};
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_SPEAKING, NULL);
    unsigned starts = talk_starts, stops = talk_stops;
    assert(room_ui_watch_menu("settings") == ESP_OK);
    lv_obj_t *back_to_call = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call"));
    assert(room_ui_apply_display_brightness(0) == ESP_OK);
    click_talk(back_to_call);
    assert(brightness > 0 && visible_watch_text("Settings") && talk_stops == stops);
    click_talk(back_to_call);
    assert(visible_watch_text("Live call") && talk_stops == stops);

    assert(room_ui_watch_menu("settings") == ESP_OK);
    back_to_call = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call"));
    touch_talk(back_to_call, true);
    assert(room_ui_watch_menu("call") == ESP_OK);
    touch_talk(back_to_call, false);
    assert(talk_stops == stops); // The old Return press cannot become End call.
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(visible_watch_text("Return to call") && !visible_watch_text("End call"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call")));
    assert(visible_watch_text("Live call") && talk_stops == stops);
    assert(room_ui_watch_menu("settings") == ESP_OK);
    back_to_call = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call"));
    touch_talk(back_to_call, true);
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_IDLE, NULL);
    touch_talk(back_to_call, false);
    assert(talk_starts == starts && talk_stops == stops);

    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_SPEAKING, NULL);
    retained_kind = ROOM_CANVAS_RETAINED_IMAGE;
    assert(room_ui_watch_menu("canvas") == ESP_OK && canvas_active);
    assert(!visible_watch_text("Stop Talk"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call")));
    assert(!canvas_active && visible_watch_text("Live call") && talk_stops == stops);
    retained_kind = ROOM_CANVAS_RETAINED_NONE;
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("home") == ESP_OK);
    expire_watch_hint();
    puts("watch call return: Home, subpages and Canvas return without hangup; wake-only and stale presses passed");
}

static uint32_t avatar_hash(int x, int y, int size)
{
    lv_refr_now(display);
    uint32_t hash = 2166136261u;
    for (int row = y; row < y + size; ++row)
        for (int col = x; col < x + size; ++col)
            for (int channel = 0; channel < 3; ++channel)
                hash = (hash ^ frame[(row * width + col) * 4 + channel]) * 16777619u;
    return hash;
}

static void check_watch_connection(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    wifi_status = (esp_openclaw_node_wifi_status_t){.connected = true, .has_saved_network = true,
        .ap_info_valid = true, .ssid = "Studio Wi-Fi", .ip = "192.0.2.20", .rssi = -65, .channel = 6};
    room_ui_store_facts(&facts);
    assert(room_ui_watch_menu("connection") == ESP_OK);
    lv_obj_t *details = find_visible_fragment(lv_layer_top(), "Network\nStudio Wi-Fi");
    assert(details && strstr(lv_label_get_text(details), "-65 dBm / ch 6"));
    assert(strstr(lv_label_get_text(details), "IP address\n192.0.2.20"));
    assert(visible_watch_text("Gateway: Connected") && visible_watch_text("Talk: Ready"));
    lv_area_t area;
    lv_obj_get_coords(lv_obj_get_parent(details), &area);
    assert(area.x1 >= 26 && area.x2 < 342 && area.y1 >= 160 && area.y2 == 431);
    unsigned reads = wifi_reads;
    for (unsigned i = 0; i < 10; ++i) room_ui_refresh();
    assert(wifi_reads == reads);
    wifi_status.rssi = -51;
    status_tick();
    assert(wifi_reads > reads && strstr(lv_label_get_text(details), "-51 dBm"));
    char output[1024];
    if (path) { snprintf(output, sizeof(output), "%s-connection-online.ppm", path); write_frame(output); }
    wifi_status.ap_info_valid = false;
    status_tick();
    assert(strstr(lv_label_get_text(details), "Signal\nUnavailable"));
    assert(!strstr(lv_label_get_text(details), "dBm"));
    wifi_status.connected = false;
    wifi_status.last_disconnect_reason = 201;
    status_tick();
    assert(strstr(lv_label_get_text(details), "Wi-Fi offline"));
    assert(strstr(lv_label_get_text(details), "Disconnect code: 201"));
    assert(!strstr(lv_label_get_text(details), "192.0.2.20"));
    if (path) { snprintf(output, sizeof(output), "%s-connection-offline.ppm", path); write_frame(output); }
    lv_obj_update_layout(lv_layer_top());
    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen);
    touch_point = (lv_point_t){180, 330}; touch_state = LV_INDEV_STATE_PRESSED;
    lv_indev_read(touchscreen); lv_tick_inc(40);
    touch_point.y = 180; lv_indev_read(touchscreen); lv_tick_inc(40);
    lv_obj_t *scrolled = lv_indev_get_scroll_obj(touchscreen);
    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen);
    // This bounded readout fits the Watch. A swipe must not activate a
    // control or move a different page, even when there is no overflow.
    assert(scrolled == NULL || scrolled == lv_obj_get_parent(details));
    for (unsigned i = 0; i < 30; ++i) { lv_tick_inc(20); lv_timer_handler(); }
    assert(visible_watch_text("Connection") && visible_watch_text("Gateway: Connected"));
    int32_t position = lv_obj_get_scroll_y(lv_obj_get_parent(details));
    status_tick();
    assert(lv_obj_get_scroll_y(lv_obj_get_parent(details)) == position);
    facts.gateway = ROOM_UI_GATEWAY_OFFLINE;
    room_ui_store_facts(&facts);
    reads = wifi_reads;
    room_ui_refresh();
    assert(wifi_reads == reads + 1 && visible_watch_text("Gateway: Offline"));
    assert(room_ui_apply_display_brightness(0) == ESP_OK);
    reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads);
    fail_brightness = true;
    assert(room_ui_apply_display_brightness(60) == ESP_ERR_TIMEOUT);
    status_tick();
    assert(wifi_reads == reads);
    fail_brightness = false;
    assert(room_ui_apply_display_brightness(60) == ESP_OK && wifi_reads > reads);
    assert(room_ui_watch_menu("settings") == ESP_OK);
    reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads + 1);
    wifi_status.has_saved_network = false;
    assert(room_ui_watch_menu("connection") == ESP_OK);
    details = find_visible_fragment(lv_layer_top(), "Wi-Fi not set up");
    assert(details && strstr(lv_label_get_text(details), "Phone pairing is not available yet"));
    assert(lv_obj_get_scroll_y(lv_obj_get_parent(details)) == 0);
    if (path) { snprintf(output, sizeof(output), "%s-connection-setup.ppm", path); write_frame(output); }
    lv_obj_t *back = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Settings"));
    // Make the poll due before pressing so its refresh happens during a
    // short tap, rather than changing the gesture into a long press.
    now_us += 1000000;
    lv_tick_inc(1000);
    touch_talk(back, true);
    wifi_status.has_saved_network = true;
    lv_timer_handler();
    touch_talk(back, false);
    assert(visible_watch_text("Settings"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    wifi_status = (esp_openclaw_node_wifi_status_t){.connected = true};
    expire_watch_hint();
    puts("watch Connection: sampled facts, unknown readings, swipe safety, setup, sleep and hidden-page polling passed");
}

static void check_watch_agents(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("menu") == ESP_OK);
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LIST "  Agents")));
    assert(agent_open && agent_offset == 0);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Loading agents...")));
    assert(!visible_watch_text("Start Talk"));
    room_agents_snapshot_t roster = {.state = ROOM_AGENTS_READY, .revision = 1,
        .page = {.count = 8, .total = 10, .main_key = "main"}};
    for (unsigned i = 0; i < 8; ++i) {
        snprintf(roster.page.agents[i].id, sizeof(roster.page.agents[i].id), "agent-%u", i);
        snprintf(roster.page.agents[i].name, sizeof(roster.page.agents[i].name), "Assistant %u", i);
    }
    strcpy(roster.page.agents[0].name, "Kitsune");
    strcpy(roster.page.agents[0].emoji, "🦊");
    room_ui_store_agents(&roster);
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "Kitsune")));
    lv_obj_t *first = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Kitsune"));
    lv_obj_t *list = lv_obj_get_parent(first);
    lv_obj_update_layout(list);
    lv_area_t bounds;
    lv_obj_get_coords(list, &bounds);
    lv_area_t pager;
    lv_obj_get_coords(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_REFRESH "  Refresh")), &pager);
    assert(bounds.x1 >= 0 && bounds.x2 < width && bounds.y1 >= 100 && bounds.y2 < pager.y1);
    assert(pager.y2 == 431);
    char output[1024];
    if (path) { snprintf(output, sizeof(output), "%s-agents.ppm", path); write_frame(output); }
    uint32_t fox = avatar_hash(38, 128, 36);
    strcpy(roster.page.agents[0].emoji, "🦞");
    ++roster.revision;
    room_ui_store_agents(&roster);
    assert(avatar_hash(38, 128, 36) != fox);
    if (path) { snprintf(output, sizeof(output), "%s-agents-lobster.ppm", path); write_frame(output); }
    // Tap the image itself: it must not swallow its owning row's gesture.
    lv_obj_t *image = NULL;
    for (unsigned i = 0; i < lv_obj_get_child_count(first); ++i) {
        lv_obj_t *child = lv_obj_get_child(first, i);
        if (lv_obj_check_type(child, &lv_image_class)) image = child;
    }
    assert(image && lv_obj_is_visible(image));
    click_talk(image);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Agent ID\nagent-0")));
    uint32_t lobster = avatar_hash(32, 112, 64);
    strcpy(roster.page.agents[0].emoji, "🦊");
    ++roster.revision;
    room_ui_store_agents(&roster);
    assert(avatar_hash(32, 112, 64) != lobster);
    strcpy(roster.page.agents[0].emoji, "🔮");
    ++roster.revision;
    room_ui_store_agents(&roster);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "K")));
    if (path) { snprintf(output, sizeof(output), "%s-agent-initials.ppm", path); write_frame(output); }
    strcpy(roster.page.agents[0].emoji, "🦊");
    ++roster.revision;
    room_ui_store_agents(&roster);
    lv_obj_t *choose = lv_obj_get_parent(find_text(lv_layer_top(), "Use for next Talk"));
    unsigned selections = agent_selections, starts = talk_starts;
    click_talk(choose);
    assert(agent_selections == selections + 1 && selected_revision == roster.revision);
    assert(strcmp(selected_agent, "agent-0") == 0);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Choosing...")));
    assert(!visible_watch_text("Choosing agent..."));
    assert(talk_starts == starts); // No start before the owner acknowledges its target.
    room_ui_talk_target_t target = {.selected = true, .revision = 1, .id = "agent-0", .name = "Kitsune",
        .avatar = {.kind = ESP_OPENCLAW_AVATAR_FOX}};
    room_ui_store_talk_target(&target);
    room_ui_agent_selection_complete(ESP_OK);
    room_ui_refresh();
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Selected for next Talk")));
    assert(!visible_watch_text("with Kitsune"));
    assert(talk_starts == starts);
    if (path) { snprintf(output, sizeof(output), "%s-agent-detail.ppm", path); write_frame(output); }
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(!visible_watch_text("with Kitsune"));
    assert(lv_obj_is_visible(watch_agent_button));
    assert(visible_watch_text("Kitsune"));
    write_frame(NULL);
    uint32_t home_fox = avatar_hash(34, 47, 28);
    target.avatar.kind = ESP_OPENCLAW_AVATAR_LOBSTER;
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    write_frame(NULL);
    assert(home_fox != avatar_hash(34, 47, 28));
    target.avatar.kind = ESP_OPENCLAW_AVATAR_TEXT;
    strcpy(target.avatar.text, "KI");
    lv_obj_t *name = find_visible_text(watch_agent_button, "Kitsune");
    assert(name != NULL);
    strcpy(target.name, "A very long agent name that must fit in the Home header");
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    assert(visible_watch_text("KI"));
    lv_obj_update_layout(watch_agent_button);
    lv_area_t name_area, header_area;
    lv_obj_get_coords(name, &name_area);
    lv_obj_get_coords(watch_agent_button, &header_area);
    assert(name_area.x1 > header_area.x1 && name_area.x2 < header_area.x2);
    assert(name_area.y1 >= header_area.y1 && name_area.y2 < header_area.y2);
    strcpy(target.name, "Kitsune");
    target.avatar.kind = ESP_OPENCLAW_AVATAR_FOX;
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    if (path) { snprintf(output, sizeof(output), "%s-home-agent.ppm", path); write_frame(output); }
    expire_watch_hint();
    assert(brightness == 0);
    click_talk(watch_agent_button);
    assert(brightness > 0 && lv_obj_is_visible(watch_agent_button));
    click_talk(watch_agent_button);
    assert(visible_watch_text("Agents") && !lv_obj_is_visible(watch_agent_button));
    assert(talk_starts == starts && agent_selections == selections + 1);
    assert(room_ui_watch_menu("home") == ESP_OK);
    // A new press cannot use a changed recipient before the button is repainted.
    assert(room_ui_watch_menu("call") == ESP_OK);
    lv_obj_t *start = lv_obj_get_parent(find_text(lv_layer_top(), "Start call"));
    click_talk(start);
    ++starts;
    assert(talk_starts == starts && talk_recipient == target.revision);
    strcpy(target.name, "Builder");
    strcpy(target.id, "builder");
    ++target.revision;
    room_ui_store_talk_target(&target);
    click_talk(start);
    assert(talk_starts == starts);
    assert(visible_watch_text("with Kitsune"));
    strcpy(target.name, "Kitsune");
    strcpy(target.id, "agent-0");
    ++target.revision;
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    // Changing the target also cancels a held Start press.
    touch_talk(start, true);
    target.expired = true;
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    touch_talk(start, false);
    assert(talk_starts == starts);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Choose an agent")));
    assert(!visible_watch_text("Start call"));
    assert(!visible_watch_text("with Kitsune"));
    target.expired = false;
    room_ui_store_talk_target(&target);
    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    assert(!visible_watch_text("with Kitsune"));
    assert(!lv_obj_is_visible(watch_agent_button));
    assert(room_ui_watch_menu("agents") == ESP_OK);
    room_ui_store_agents(&roster);
    click_talk(first);
    unsigned stops = talk_stops;
    assert(visible_watch_text("Return to call") && !visible_watch_text("Stop Talk"));
    assert(talk_stops == stops);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Agent ID\nagent-0")));
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LEFT " Agents")));
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Agents")));

    // A replacement roster cannot transfer a held press to the new row.
    touch_talk(first, true);
    ++roster.revision;
    strcpy(roster.page.agents[0].id, "replacement");
    strcpy(roster.page.agents[0].name, "Replacement");
    room_ui_store_agents(&roster);
    touch_talk(first, false);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Agents")));
    assert(!lv_obj_is_visible(find_text(lv_layer_top(), "Agent ID\nagent-0")));

    // A stored disconnect fences input even before a busy display can repaint.
    touch_talk(first, true);
    deny_display = true;
    room_agents_snapshot_t offline = {.state = ROOM_AGENTS_OFFLINE, .revision = roster.revision + 1};
    room_ui_store_agents(&offline);
    touch_talk(first, false);
    deny_display = false;
    room_ui_refresh();
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Gateway offline\n\nReconnect to browse agents.")));
    const struct { room_agents_state_t state; const char *message; } states[] = {
        {ROOM_AGENTS_TIMEOUT, "Request timed out\n\nRefresh to try again."},
        {ROOM_AGENTS_ERROR, "Agents unavailable\n\nCheck Gateway access, then refresh."},
        {ROOM_AGENTS_TOO_LARGE, "Directory is too large\n\nOpen agents in the mobile app."},
        {ROOM_AGENTS_EMPTY, "No agents yet\n\nAdd an agent in OpenClaw."},
        {ROOM_AGENTS_IDLE, "Directory paused\n\nRefresh to load agents."},
    };
    for (unsigned i = 0; i < sizeof(states) / sizeof(*states); ++i) {
        offline.state = states[i].state;
        room_ui_store_agents(&offline);
        assert(lv_obj_is_visible(find_text(lv_layer_top(), states[i].message)));
    }
    unsigned requests = agent_requests;
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_REFRESH "  Refresh")));
    assert(agent_requests == requests + 1 && agent_open && agent_offset == 0);
    roster.revision = offline.revision + 1;
    room_ui_store_agents(&roster);
    // Drag the list through the real pointer input, without opening a row.
    touch_talk(first, true);
    touch_point.y -= 80;
    lv_indev_read(touchscreen);
    lv_tick_inc(40);
    touch_state = LV_INDEV_STATE_RELEASED;
    lv_indev_read(touchscreen);
    lv_tick_inc(40);
    assert(lv_obj_get_scroll_y(list) > 0);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Agents")));
    requests = agent_requests;
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_RIGHT)));
    assert(agent_requests == requests + 1 && agent_offset == 8);
    roster.page.offset = 8;
    roster.page.count = 0;
    roster.state = ROOM_AGENTS_EMPTY;
    ++roster.revision;
    room_ui_store_agents(&roster);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "No agents on this page.\n\nGo back or refresh the list.")));
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LEFT)));
    assert(agent_offset == 0);
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LEFT " Menu")));
    assert(!agent_open && lv_obj_is_visible(find_text(lv_layer_top(), "Menu")));
    assert(room_ui_watch_menu("home") == ESP_OK);
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(visible_watch_text("Ready when you are") && visible_watch_text("Kitsune"));
    assert(room_ui_watch_menu("agents") == ESP_OK);
    target.expired = true;
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    selections = agent_selections;
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), "Use default")));
    assert(agent_selections == selections + 1 && selected_agent[0] == '\0' && selected_revision == 0);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Choosing...")));
    assert(!visible_watch_text("Choosing agent..."));
    assert(talk_starts == starts);
    target = (room_ui_talk_target_t){0};
    room_ui_store_talk_target(&target);
    room_ui_agent_selection_complete(ESP_OK);
    room_ui_refresh();
    lv_obj_t *default_button = lv_obj_get_parent(find_text(lv_layer_top(), "Default"));
    assert(lv_obj_has_state(default_button, LV_STATE_DISABLED));
    click_talk(default_button);
    assert(agent_selections == selections + 1);
    assert(!visible_watch_text("Start Talk"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(visible_watch_text("Automatic") && !visible_watch_text("with default agent"));
    assert(visible_watch_text("Ready when you are"));
    assert(!visible_watch_text("Tap to start a live conversation"));
    assert(room_ui_watch_menu("call") == ESP_OK);
    assert(visible_watch_text("Start call") && visible_watch_text("with default agent"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    puts("watch agents: acknowledged selection, next-call identity, paging and fenced pointer input passed");
}

static void check_watch_agent_detail(const char *path)
{
    room_agents_snapshot_t roster = {.state = ROOM_AGENTS_READY, .revision = 60,
        .page = {.count = 1, .total = 1, .main_key = "main"}};
    strcpy(roster.page.agents[0].name, "WWW Architecture and planning assistant for all project: Kitsune");
    strcpy(roster.page.agents[0].id, "architecture-planning-assistant-for-projects-0123456789012345678");
    strcpy(roster.page.agents[0].emoji, "🦊");
    const char *note_text = "Applies to your next call.\nThe current call stays with its agent.";
    unsigned starts = talk_starts, stops = talk_stops, selections = agent_selections;
    for (int reading = OPENCLAW_READING_STANDARD; reading <= OPENCLAW_READING_LARGE; ++reading) {
        openclaw_reading_set_size(reading);
        for (int density = OPENCLAW_DENSITY_COMPACT; density <= OPENCLAW_DENSITY_COMFORTABLE; ++density) {
            openclaw_density_set(density);
            assert(room_ui_watch_menu("agents") == ESP_OK);
            room_ui_store_agents(&roster);
            click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), roster.page.agents[0].name)));
            lv_obj_t *name = find_visible_text(lv_layer_top(), roster.page.agents[0].name);
            lv_obj_t *body = lv_obj_get_parent(name);
            char identity[80]; snprintf(identity, sizeof(identity), "Agent ID\n%s", roster.page.agents[0].id);
            lv_obj_t *id = find_text(body, identity), *note = find_text(body, note_text);
            lv_obj_t *choose = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Use for next Talk"));
            lv_obj_t *chats = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LIST "  Conversations"));
            for (int active = 0; active <= 1; ++active) {
                room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
                    .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = active ? ROOM_UI_TALK_ACTIVE : ROOM_UI_TALK_READY};
                room_ui_store_facts(&facts); room_ui_refresh();
                lv_obj_scroll_to_y(body, 0, LV_ANIM_OFF);
                lv_obj_update_layout(body);
                if (path) {
                    char output[1024]; snprintf(output, sizeof(output), "%s-agent-long-%d-%d-%d.ppm", path, reading, density, active);
                    write_frame(output);
                }
                assert(id && note);
                lv_obj_t *labels[] = {name, id, note};
                for (unsigned i = 0; i < 3; ++i) {
                    const lv_font_t *font = lv_obj_get_style_text_font(labels[i], 0);
                    lv_point_t last;
                    lv_label_get_letter_pos(labels[i], strlen(lv_label_get_text(labels[i])) - 1, &last);
                    assert(last.y + font->line_height <= lv_obj_get_height(labels[i]));
                    assert(font == openclaw_reading_font());
                }
                lv_area_t body_area, name_area, id_area, note_area, choose_area, chats_area;
                lv_obj_get_coords(body, &body_area); lv_obj_get_coords(name, &name_area);
                lv_obj_get_coords(id, &id_area); lv_obj_get_coords(note, &note_area);
                lv_obj_get_coords(choose, &choose_area); lv_obj_get_coords(chats, &chats_area);
                assert(name_area.y2 < id_area.y1 && id_area.y2 < note_area.y1);
                assert(body_area.y1 >= 112 && body_area.y2 < choose_area.y1);
                assert(choose_area.y2 < chats_area.y1 && chats_area.y2 < (active ? 370 : 432));
                bool overflow = note_area.y2 > body_area.y2;
                if (overflow) assert(lv_obj_get_scroll_bottom(body) > 0);
                lv_obj_scroll_to_view(note, LV_ANIM_OFF);
                lv_obj_update_layout(body);
                if (overflow) assert(lv_obj_get_scroll_y(body) > 0);
                lv_obj_get_coords(note, &note_area);
                assert(note_area.y1 >= body_area.y1 && note_area.y2 <= body_area.y2);
                int32_t scroll = lv_obj_get_scroll_y(body);
                room_ui_refresh();
                assert(lv_obj_get_scroll_y(body) == scroll);
                lv_area_t fixed;
                lv_obj_get_coords(choose, &fixed);
                assert(fixed.y1 == choose_area.y1 && fixed.y2 == choose_area.y2);
                if (path && reading == OPENCLAW_READING_LARGE && active) {
                    char output[1024]; snprintf(output, sizeof(output), "%s-agent-long-end-%d.ppm", path, density);
                    write_frame(output);
                }
                if (reading == OPENCLAW_READING_LARGE && density == OPENCLAW_DENSITY_COMFORTABLE && active) {
                    lv_obj_scroll_to_y(body, 0, LV_ANIM_OFF);
                    touch_talk(name, true);
                    touch_point.y -= 80; lv_indev_read(touchscreen); lv_tick_inc(40);
                    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
                    assert(lv_obj_get_scroll_y(body) > 0 && agent_selections == selections);
                    click_talk(choose);
                    assert(agent_selections == selections + 1 && strcmp(selected_agent, roster.page.agents[0].id) == 0);
                    room_ui_agent_selection_complete(ESP_OK);
                }
            }
            assert(room_ui_watch_menu("home") == ESP_OK);
        }
    }
    assert(talk_starts == starts && talk_stops == stops && agent_selections == selections + 1);
    room_ui_facts_t ready = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&ready);
    openclaw_reading_set_size(OPENCLAW_READING_STANDARD);
    openclaw_density_set(OPENCLAW_DENSITY_COMPACT);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("home") == ESP_OK);
    puts("watch agent detail: full identities, reading sizes, scroll reachability and fixed call-safe actions passed");
}

static room_voice_snapshot_t composer_draft;
static unsigned composer_sends, composer_hides;
static char composer_sent[ESP_OPENCLAW_CHAT_TEXT_BYTES];
static void text_action(room_voice_action_t action, uint32_t generation, uint64_t revision, uint64_t owner, const char *text)
{
    assert(critical_depth == 0);
    if (action == ROOM_TEXT_BEGIN) {
        composer_draft = (room_voice_snapshot_t){.state = ROOM_VOICE_DRAFT, .generation = generation,
            .recipient_revision = revision, .owner_incarnation = owner, .reader = true};
        strcpy(composer_draft.recipient, "Reader agent");
        strcpy(composer_draft.conversation, "Selected conversation");
        strcpy(composer_draft.detail, "Enable Messaging in Settings to send.");
        room_ui_store_voice(&composer_draft);
    } else if (action == ROOM_VOICE_SEND) {
        assert(revision == composer_draft.recipient_revision && owner == composer_draft.owner_incarnation);
        ++composer_sends;
        snprintf(composer_sent, sizeof(composer_sent), "%s", text);
    } else if (action == ROOM_VOICE_HIDE) ++composer_hides;
}

static lv_obj_t *find_type(lv_obj_t *parent, const lv_obj_class_t *type)
{
    if (!lv_obj_is_visible(parent)) return NULL;
    if (lv_obj_check_type(parent, type)) return parent;
    for (unsigned i = 0; i < lv_obj_get_child_count(parent); ++i) {
        lv_obj_t *found = find_type(lv_obj_get_child(parent, i), type);
        if (found != NULL) return found;
    }
    return NULL;
}

static void draw_handwriting(lv_obj_t *ink, bool press)
{
    lv_obj_update_layout(lv_layer_top());
    lv_area_t bounds;
    lv_obj_get_coords(ink, &bounds);
    int x = bounds.x1 + lv_area_get_width(&bounds) / 3;
    int y = bounds.y1 + 12;
    touch_point = (lv_point_t){x, y};
    touch_state = LV_INDEV_STATE_PRESSED; lv_indev_read(touchscreen); lv_tick_inc(40);
    if (press) {
        touch_point.y = bounds.y2 - 12;
        lv_indev_read(touchscreen); lv_tick_inc(40);
        touch_point.x += (lv_area_get_height(&bounds) - 24) * 3 / 5;
        lv_indev_read(touchscreen); lv_tick_inc(40);
    }
    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
}

static void check_handwriting(lv_obj_t *panel, lv_obj_t *editor, const char *path)
{
    room_voice_snapshot_t original = composer_draft;
    unsigned sends = composer_sends;
    composer_draft.can_send = true;
    composer_draft.detail[0] = '\0';
    room_messaging_snapshot_t access = {.state = ROOM_MESSAGING_READY, .connected = true};
    room_ui_store_messaging(&access);
    room_ui_store_voice(&composer_draft); room_ui_refresh();
    lv_textarea_set_text(editor, "");
    click_talk(lv_obj_get_parent(find_visible_text(panel, "Handwrite")));
    lv_obj_t *pad = lv_obj_get_parent(lv_obj_get_parent(find_visible_text(panel, "Recognize")));
    lv_obj_t *ink = lv_obj_get_child(pad, 0);
    lv_obj_t *accept = lv_obj_get_parent(find_visible_text(pad, "Accept"));
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Recognize")));
    assert(find_visible_fragment(pad, "Draw a larger character") != NULL);
    assert(lv_obj_has_state(accept, LV_STATE_DISABLED));
    // Dark-screen ink wakes only; a tap also cannot become a recognized letter.
    assert(room_board_display_brightness_set(0) == ESP_OK);
    draw_handwriting(ink, true);
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Recognize")));
    assert(find_visible_fragment(pad, "Draw a larger character") != NULL && brightness > 0);
    draw_handwriting(ink, false);
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Recognize")));
    assert(lv_obj_has_state(accept, LV_STATE_DISABLED));
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Clear")));
    draw_handwriting(ink, true);
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Recognize")));
    assert(find_visible_text(pad, "l") != NULL && lv_obj_has_state(accept, LV_STATE_DISABLED));
    assert(lv_textarea_get_text(editor)[0] == '\0');
    click_talk(lv_obj_get_parent(find_visible_text(pad, "l")));
    assert(!lv_obj_has_state(accept, LV_STATE_DISABLED));
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-handwriting.ppm", path);
        write_frame(output);
    }
    click_talk(accept);
    assert(strcmp(lv_textarea_get_text(editor), "l") == 0);
    assert(lv_obj_has_state(accept, LV_STATE_DISABLED));
    // Case is explicit, and every new stroke clears the previous candidates.
    click_talk(lv_obj_get_parent(find_visible_text(pad, "abc")));
    draw_handwriting(ink, true);
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Recognize")));
    click_talk(lv_obj_get_parent(find_visible_text(pad, "L")));
    click_talk(accept);
    assert(strcmp(lv_textarea_get_text(editor), "lL") == 0);
    draw_handwriting(ink, true);
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Recognize")));
    click_talk(lv_obj_get_parent(find_visible_text(pad, "L")));
    touch_talk(accept, true);
    room_voice_snapshot_t saved = composer_draft;
    composer_draft.state = ROOM_VOICE_UNAVAILABLE;
    strcpy(composer_draft.detail, "Destination changed. Cancel and open a new reply.");
    room_ui_store_voice(&composer_draft); room_ui_refresh();
    touch_talk(accept, false);
    assert(strcmp(lv_textarea_get_text(editor), "lL") == 0);
    assert(find_visible_fragment(panel, "Destination changed.") != NULL);
    composer_draft = saved;
    room_ui_store_voice(&composer_draft); room_ui_refresh();
    assert(lv_obj_has_state(accept, LV_STATE_DISABLED));
    // Bounded recording must expose overflow, never classify a silently cut stroke.
    lv_area_t bounds;
    lv_obj_get_coords(ink, &bounds);
    touch_point = (lv_point_t){bounds.x1 + 30, bounds.y1 + 30};
    touch_state = LV_INDEV_STATE_PRESSED; lv_indev_read(touchscreen); lv_tick_inc(40);
    for (unsigned i = 0; i < 514; ++i) {
        touch_point.x = bounds.x1 + 30 + i % 2 * 20;
        lv_indev_read(touchscreen); lv_tick_inc(40);
    }
    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
    assert(find_visible_fragment(pad, "Too many points.") != NULL);
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Recognize")));
    assert(lv_obj_has_state(accept, LV_STATE_DISABLED));
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Clear")));
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Keyboard")));
    assert(strcmp(lv_textarea_get_text(editor), "lL") == 0 && find_visible_text(panel, "Review") != NULL);
    click_talk(lv_obj_get_parent(find_visible_text(panel, "Review")));
    assert(find_visible_text(panel, "lL") != NULL);
    assert(!lv_obj_has_state(lv_obj_get_parent(find_visible_text(panel, "Send")), LV_STATE_DISABLED));
    assert(composer_sends == sends);
    click_talk(lv_obj_get_parent(find_visible_text(panel, "Edit")));
    // Reopening starts with no ink/candidate while the draft stays intact.
    click_talk(lv_obj_get_parent(find_visible_text(panel, "Handwrite")));
    assert(lv_obj_has_state(accept, LV_STATE_DISABLED));
    click_talk(lv_obj_get_parent(find_visible_text(pad, "Keyboard")));
    composer_draft = original;
    access = (room_messaging_snapshot_t){.state = ROOM_MESSAGING_REQUIRED};
    room_ui_store_messaging(&access);
    room_ui_store_voice(&composer_draft); room_ui_refresh();
}

static const char latin_text[] = "Barış · Çağrı · İğüşö · café · Łódź";

#if LV_FONT_MONTSERRAT_28 && LV_FONT_MONTSERRAT_36
static void check_tab5_latin(lv_obj_t *panel, const char *path, const char *screen)
{
    static const uint32_t points[] = {0xe7, 0xc7, 0x11f, 0x11e, 0x131, 0x130,
                                      0xf6, 0xd6, 0x15f, 0x15e, 0xfc, 0xdc, 0xe9, 0x141};
    for (int large = 0; large <= 1; ++large) {
        openclaw_reading_set_size(large ? OPENCLAW_READING_LARGE : OPENCLAW_READING_STANDARD);
        room_ui_refresh();
        lv_obj_t *label = find_visible_fragment(panel, latin_text);
        assert(label);
        const lv_font_t *font = lv_obj_get_style_text_font(label, 0);
        assert(font == (large ? room_tab5_font_36() : room_tab5_font_28()));
        for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); ++i) {
            lv_font_glyph_dsc_t glyph;
            assert(lv_font_get_glyph_dsc(font, &glyph, points[i], 0));
            assert(!glyph.is_placeholder && glyph.box_w && glyph.box_h && glyph.resolved_font == font->fallback);
            assert(glyph.ofs_y >= -font->base_line);
            assert(glyph.ofs_y + glyph.box_h <= font->line_height - font->base_line);
        }
        if (path) {
            char output[1024];
            snprintf(output, sizeof(output), "%s-%s-%d.ppm", path, screen, large ? 36 : 28);
            write_frame(output);
        }
    }
    openclaw_reading_set_size(OPENCLAW_READING_STANDARD);
    room_ui_refresh();
}
#endif

static void check_reader_composer(const char *path)
{
    room_ui_set_voice_action_handler(text_action);
    room_voice_snapshot_t idle = {.owner_incarnation = 77};
    room_ui_store_voice(&idle);
    unsigned sends = composer_sends, hides = composer_hides;
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Write reply")));
    assert(visible_watch_text("Write message") && composer_sends == sends);
    lv_obj_t *panel = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Write message"));
    lv_obj_t *editor = find_type(panel, &lv_textarea_class);
    assert(editor != NULL && lv_textarea_get_text(editor)[0] == '\0');
    if (width < 500) {
        click_talk(lv_obj_get_parent(find_visible_text(panel, "a")));
        click_talk(lv_obj_get_parent(find_visible_text(panel, "b")));
        click_talk(lv_obj_get_parent(find_visible_text(panel, LV_SYMBOL_LEFT)));
        click_talk(lv_obj_get_parent(find_visible_text(panel, LV_SYMBOL_BACKSPACE)));
        click_talk(lv_obj_get_parent(find_visible_text(panel, "c")));
        assert(strcmp(lv_textarea_get_text(editor), "cb") == 0);
        click_talk(lv_obj_get_parent(find_visible_text(panel, "Next keys")));
        click_talk(lv_obj_get_parent(find_visible_text(panel, "g")));
        assert(strcmp(lv_textarea_get_text(editor), "cgb") == 0);
    } else {
        lv_obj_t *keyboard = find_type(panel, &lv_keyboard_class);
        assert(keyboard != NULL);
        // The first QWERTY touch wakes only, without inserting a hidden character.
        assert(room_board_display_brightness_set(0) == ESP_OK);
        touch_point = (lv_point_t){290, 406};
        touch_state = LV_INDEV_STATE_PRESSED; lv_indev_read(touchscreen); lv_tick_inc(40);
        touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
        assert(lv_textarea_get_text(editor)[0] == '\0' && brightness > 0);
        // Touch the maintained QWERTY key through the real LVGL input device.
        touch_point = (lv_point_t){290, 406};
        touch_state = LV_INDEV_STATE_PRESSED; lv_indev_read(touchscreen); lv_tick_inc(40);
        touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
        assert(strcmp(lv_textarea_get_text(editor), "q") == 0);
        // Checkmark and keyboard/hide both have a visible, non-sending result.
        const int key_x[] = {1050, 230};
        for (unsigned i = 0; i < 2; ++i) {
            touch_point = (lv_point_t){key_x[i], 572};
            touch_state = LV_INDEV_STATE_PRESSED; lv_indev_read(touchscreen); lv_tick_inc(40);
            touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
            assert(visible_watch_text("Review message") && composer_sends == sends);
            assert(strcmp(lv_textarea_get_text(editor), "q") == 0);
            click_talk(lv_obj_get_parent(find_visible_text(panel, "Edit")));
            assert(lv_obj_is_visible(keyboard));
        }
    }
    check_handwriting(panel, editor, path);
    lv_textarea_set_text(editor, "caf\xc3\xa9");
    lv_textarea_set_cursor_pos(editor, LV_TEXTAREA_CURSOR_LAST);
    lv_textarea_delete_char(editor);
    assert(strcmp(lv_textarea_get_text(editor), "caf") == 0);
    lv_textarea_add_text(editor, "\xc3\xa9");
    char full[ESP_OPENCLAW_CHAT_TEXT_BYTES];
    memset(full, 'x', sizeof(full) - 2); full[sizeof(full) - 2] = '\0';
    lv_textarea_set_text(editor, full);
    lv_textarea_add_text(editor, "\xc3\xa9");
    assert(strlen(lv_textarea_get_text(editor)) == sizeof(full) - 2);
    lv_textarea_add_char(editor, 'y');
    assert(strlen(lv_textarea_get_text(editor)) == sizeof(full) - 1);
    lv_textarea_add_char(editor, 'z');
    assert(strlen(lv_textarea_get_text(editor)) == sizeof(full) - 1);
    if (width < 500) {
        click_talk(lv_obj_get_parent(find_visible_text(panel, LV_SYMBOL_BACKSPACE)));
    } else {
        touch_point = (lv_point_t){1080, 406};
        touch_state = LV_INDEV_STATE_PRESSED; lv_indev_read(touchscreen); lv_tick_inc(40);
        touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
    }
    assert(strlen(lv_textarea_get_text(editor)) == sizeof(full) - 2);
    assert(find_visible_fragment(panel, "Draft full:") == NULL);
    if (width < 500) {
        click_talk(lv_obj_get_parent(find_visible_text(panel, "g")));
    } else {
        touch_point = (lv_point_t){290, 406};
        touch_state = LV_INDEV_STATE_PRESSED; lv_indev_read(touchscreen); lv_tick_inc(40);
        touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
    }
    assert(strlen(lv_textarea_get_text(editor)) == sizeof(full) - 1);
    assert(lv_textarea_get_text(editor)[sizeof(full) - 2] == (width < 500 ? 'g' : 'q'));
    lv_textarea_set_text(editor, "literal \\u00E9");
    click_talk(lv_obj_get_parent(find_visible_text(panel, "Review")));
    assert(find_visible_text(panel, "literal \\\\u00E9") != NULL);
    assert(find_visible_fragment(panel, "Unicode escapes show") != NULL);
    click_talk(lv_obj_get_parent(find_visible_text(panel, "Edit")));
#if LV_FONT_MONTSERRAT_28 && LV_FONT_MONTSERRAT_36
    if (width == 1280) {
        lv_textarea_set_text(editor, latin_text);
        click_talk(lv_obj_get_parent(find_visible_text(panel, "Review")));
        check_tab5_latin(panel, path, "latin-review");
        click_talk(lv_obj_get_parent(find_visible_text(panel, "Edit")));
    }
#endif
    lv_textarea_set_text(editor, "A reviewed reply: caf\xc3\xa9 \xf0\x9f\xa6\x8a");
    char output[1024];
    if (path) { snprintf(output, sizeof(output), "%s-composer-edit.ppm", path); write_frame(output); }
    click_talk(lv_obj_get_parent(find_visible_text(panel, "Review")));
    lv_obj_t *send = lv_obj_get_parent(find_visible_text(panel, "Send"));
    assert(lv_obj_has_state(send, LV_STATE_DISABLED) && composer_sends == sends);
    composer_draft.can_send = true; composer_draft.detail[0] = '\0';
    room_messaging_snapshot_t access = {.state = ROOM_MESSAGING_READY, .connected = true};
    room_ui_store_messaging(&access);
    room_ui_store_voice(&composer_draft); room_ui_refresh();
    assert(visible_watch_text("Review message") && !lv_obj_has_state(send, LV_STATE_DISABLED));
#if LV_FONT_MONTSERRAT_28
    if (width == 1280) assert(find_visible_text(panel, "A reviewed reply: café \\U0001F98A"));
    else
#endif
    assert(find_visible_text(panel, "A reviewed reply: caf\\u00E9 \\U0001F98A") != NULL);
    assert(find_visible_fragment(panel, "Unicode escapes show") != NULL);
    assert(!visible_watch_text(LV_SYMBOL_WIFI " Wi-Fi    /    Connected"));
    if (path) { snprintf(output, sizeof(output), "%s-composer-review.ppm", path); write_frame(output); }
    touch_talk(send, true);
    ++composer_draft.owner_incarnation;
    room_ui_store_voice(&composer_draft); // Reject a held Send before repaint.
    touch_talk(send, false);
    assert(composer_sends == sends);
    --composer_draft.owner_incarnation;
    room_ui_store_voice(&composer_draft); room_ui_refresh();
    click_talk(send);
    assert(composer_sends == sends + 1 && strcmp(composer_sent, "A reviewed reply: caf\xc3\xa9 \xf0\x9f\xa6\x8a") == 0);
    composer_draft.state = ROOM_VOICE_SEND_UNKNOWN;
    strcpy(composer_draft.detail, "Check the conversation before sending again.");
    room_ui_store_voice(&composer_draft); room_ui_refresh();
    assert(!lv_obj_is_visible(send));
    click_talk(lv_obj_get_parent(find_visible_text(panel, "Done")));
    assert(composer_hides == hides + 1 && visible_watch_text("Write reply"));
    room_ui_set_voice_action_handler(NULL);
    room_ui_store_voice(&idle);
    puts("reader composer: native edit/review, UTF8 byte/cursor/delete bounds, read-only and stale Send, explicit delivery passed");
}

static void check_watch_conversations(const char *path)
{
    assert(room_ui_watch_menu("agents") == ESP_OK);
    room_agents_snapshot_t roster = {.state = ROOM_AGENTS_READY, .revision = 20,
        .page = {.count = 1, .total = 1}};
    strcpy(roster.page.agents[0].id, "fox");
    strcpy(roster.page.agents[0].name, "Kitsune");
    strcpy(roster.page.main_key, "agent:fox:main");
    room_ui_store_agents(&roster);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Kitsune")));
    unsigned selections = agent_selections, starts = talk_starts;
    lv_obj_t *choose = lv_obj_get_parent(find_text(lv_layer_top(), "Use for next Talk"));
    deny_display = true;
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LIST "  Conversations")));
    assert(choose != NULL && !lv_obj_has_state(choose, LV_STATE_DISABLED));
    lv_obj_send_event(choose, LV_EVENT_PRESSED, NULL);
    lv_obj_send_event(choose, LV_EVENT_SHORT_CLICKED, NULL);
    assert(agent_selections == selections);
    deny_display = false;
    room_ui_refresh();
    assert(room_ui_wants_conversations());
    assert(conversation_action == ROOM_CONVERSATIONS_OPEN && conversation_revision == 20);
    assert(strcmp(conversation_agent, "fox") == 0);
    room_conversations_snapshot_t *view = calloc(1, sizeof(*view));
    assert(view != NULL);
    view->agent = roster.page.agents[0];
    view->revision = 1;
    view->state = ROOM_AGENTS_READY;
    view->page.count = ESP_OPENCLAW_DIRECTORY_PAGE_SIZE;
    view->page.has_more = true;
    view->page.next_offset = ESP_OPENCLAW_DIRECTORY_PAGE_SIZE;
    strcpy(view->page.sessions[0].title, "Planning a trip");
    strcpy(view->page.sessions[0].last_message, "Let's choose the dates.");
    strcpy(view->page.sessions[1].title, "Project notes");
    for (size_t i = 2; i < view->page.count; ++i)
        snprintf(view->page.sessions[i].title, sizeof(view->page.sessions[i].title), "Conversation %zu", i + 1);
    unsigned generation = conversation_generation;
    room_ui_store_conversations(view, generation - 1);
    assert(!visible_watch_text("Planning a trip"));
    room_ui_conversations_failed(generation - 1);
    assert(!visible_watch_text("Couldn't load conversations.\n\nGo back and refresh to try again."));
    room_ui_store_conversations(view, generation);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Planning a trip")));
    assert(watch_status_pixels(284, 307) > 0);
    char output[1024];
    if (path) { snprintf(output, sizeof(output), "%s-conversations.ppm", path); write_frame(output); }
    lv_obj_t *row = lv_obj_get_parent(find_text(lv_layer_top(), "Planning a trip"));
    touch_talk(row, true);
    ++view->revision;
    deny_display = true;
    room_ui_store_conversations(view, conversation_generation);
    touch_talk(row, false);
    deny_display = false;
    room_ui_refresh();
    assert(conversation_action == ROOM_CONVERSATIONS_OPEN);
    unsigned old_generation = conversation_generation;
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), "Project notes")));
    assert(conversation_action == ROOM_CONVERSATIONS_READ && conversation_value == 1);
    assert(visible_watch_text("Project notes"));
    room_ui_store_conversations(view, old_generation);
    assert(visible_watch_text("Project notes"));
    view->selected = 1;
    view->preview_revision = 1;
    view->preview_state = ROOM_AGENTS_READY;
    view->preview.status = ESP_OPENCLAW_PREVIEW_OK;
    view->preview.count = 4;
    strcpy(view->preview.items[0].text, "What should we work on next?");
    view->preview.items[1].role = ESP_OPENCLAW_PREVIEW_ASSISTANT;
    strcpy(view->preview.items[1].text, "Start with a small working journey. Pick an agent, read a conversation, and return without losing your place. Then verify the same journey on the watch and the Dial.");
    for (size_t i = 2; i < 4; ++i) {
        view->preview.items[i].role = ESP_OPENCLAW_PREVIEW_ASSISTANT;
        snprintf(view->preview.items[i].text, sizeof(view->preview.items[i].text),
            "Keep one clear task per screen. A conversation keeps its agent and title while the user reads. Going back restores the same place in the list. Changing connectivity must remove stale content without changing the selected Talk target.");
    }
    room_ui_store_conversations(view, conversation_generation);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), LV_SYMBOL_LEFT " Chats")));
    if (path) { snprintf(output, sizeof(output), "%s-preview.ppm", path); write_frame(output); }
    check_reader_composer(path);
    lv_obj_update_layout(lv_layer_top());
    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen);
    touch_point = (lv_point_t){180, 250}; touch_state = LV_INDEV_STATE_PRESSED;
    lv_indev_read(touchscreen); lv_tick_inc(40);
    touch_point.y = 150; lv_indev_read(touchscreen); lv_tick_inc(40);
    lv_obj_t *scrolled = lv_indev_get_scroll_obj(touchscreen);
    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
    assert(scrolled != NULL && lv_obj_get_scroll_y(scrolled) > 0);
    for (unsigned i = 0; i < 30; ++i) { lv_tick_inc(20); lv_timer_handler(); }
    assert(lv_obj_get_scroll_y(scrolled) > 0 && lv_obj_get_scroll_bottom(scrolled) >= 0);
    if (path) { snprintf(output, sizeof(output), "%s-scrolled.ppm", path); write_frame(output); }
    int32_t scroll_y = lv_obj_get_scroll_y(scrolled);
    room_ui_facts_t call_facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_ACTIVE};
    room_ui_store_facts(&call_facts); room_ui_set(ROOM_UI_SPEAKING, NULL);
    assert(lv_obj_get_height(scrolled) == 202 && visible_watch_text("Return to call"));
    lv_obj_scroll_to_y(scrolled, 10000, LV_ANIM_OFF);
    call_facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&call_facts); room_ui_set(ROOM_UI_IDLE, NULL);
    assert(lv_obj_get_height(scrolled) == 264 && lv_obj_get_scroll_bottom(scrolled) >= 0);
    assert(!visible_watch_text("Return to call") && !visible_watch_text("Start Talk"));
    lv_obj_scroll_to_y(scrolled, scroll_y, LV_ANIM_OFF);
    room_ui_talk_target_t target = {.selected = true, .id = "builder", .name = "Builder"};
    room_ui_store_talk_target(&target);
    room_conversation_context_t context = {.epoch = reader_epoch, .agent_name = "Kitsune"};
    room_ui_store_conversation_context(&context);
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(conversation_action == ROOM_CONVERSATIONS_SUSPEND);
    lv_obj_t *continue_hint = find_text(lv_layer_top(), "Continue conversation");
    lv_obj_t *continue_card = lv_obj_get_parent(continue_hint);
    assert(visible_watch_text("Continue conversation"));
    assert(visible_watch_text("Builder") && visible_watch_text("Kitsune"));
    assert(!visible_watch_text("Start Talk"));
    lv_area_t card_area;
    lv_obj_update_layout(lv_layer_top());
    lv_obj_get_coords(continue_card, &card_area);
    assert(card_area.y1 == 376 && card_area.y2 == 427);
    if (path) { snprintf(output, sizeof(output), "%s-home-continue.ppm", path); write_frame(output); }
    strcpy(target.name, "A very long agent name for the next live conversation");
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    lv_obj_update_layout(lv_layer_top());
    assert(lv_obj_is_visible(watch_agent_button) && visible_watch_text("Kitsune"));
    if (path) { snprintf(output, sizeof(output), "%s-home-talk-long-name.ppm", path); write_frame(output); }
    strcpy(target.name, "Builder");
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    strcpy(context.agent_name, "A very long agent name for this small watch display");
    room_ui_store_conversation_context(&context);
    lv_obj_update_layout(lv_layer_top());
    lv_area_t name_area, hint_area;
    lv_obj_get_coords(lv_obj_get_child(continue_card, 1), &name_area);
    lv_obj_get_coords(continue_hint, &hint_area);
    assert(name_area.x1 > card_area.x1 && name_area.x2 < card_area.x2);
    assert(lv_area_get_height(&name_area) <= 18 && name_area.y1 > hint_area.y2 && name_area.y2 < card_area.y2);
    if (path) { snprintf(output, sizeof(output), "%s-home-long-name.ppm", path); write_frame(output); }
    strcpy(context.agent_name, "Kitsune");
    room_ui_store_conversation_context(&context);

    touch_talk(continue_card, true);
    ++reader_epoch;
    touch_talk(continue_card, false);
    assert(conversation_action == ROOM_CONVERSATIONS_SUSPEND);
    room_ui_refresh();
    assert(!visible_watch_text("Continue conversation"));
    context.epoch = reader_epoch;
    room_ui_store_conversation_context(&context);
    lv_obj_send_event(continue_card, LV_EVENT_PRESSED, NULL);
    assert(room_diagnostics_open() == ESP_OK);
    room_diagnostics_close();
    lv_obj_send_event(continue_card, LV_EVENT_SHORT_CLICKED, NULL);
    assert(conversation_action == ROOM_CONVERSATIONS_SUSPEND);
    click_talk(continue_card);
    unsigned home_generation = conversation_generation;
    assert(room_ui_wants_conversation_resume(home_generation));
    ++reader_epoch;
    context.epoch = reader_epoch;
    room_ui_store_conversation_context(&context);
    assert(room_ui_watch_resume(&roster, view, reader_epoch, home_generation) == ESP_OK);
    assert(!room_ui_wants_conversation_resume(home_generation) && visible_watch_text("Continue conversation"));

    room_ui_facts_t home_facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_ACTIVE};
    room_ui_store_facts(&home_facts);
    room_ui_set(ROOM_UI_SPEAKING, NULL);
    assert(!visible_watch_text("Continue conversation"));
    assert(visible_watch_text("Conversation live") && !visible_watch_text("Return to your call"));
    unsigned stops = talk_stops;
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-home-return-call.ppm", path); write_frame(output); }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call")));
    assert(visible_watch_text("Live call") && talk_stops == stops);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "End call")));
    assert(talk_stops == stops + 1 && talk_starts == starts);
    assert(room_ui_watch_menu("home") == ESP_OK);
    home_facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&home_facts);
    room_ui_set(ROOM_UI_SETUP, "Pair this device");
    assert(!visible_watch_text("Continue conversation") && visible_watch_text("Let's get connected"));
    room_ui_set(ROOM_UI_ERROR, "Try reconnecting");
    assert(!visible_watch_text("Continue conversation") && visible_watch_text("Needs attention"));
    room_ui_set(ROOM_UI_IDLE, NULL);
    target.expired = true;
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    assert(visible_watch_text("Continue conversation") && visible_watch_text("Choose an agent"));
    target.expired = false;
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    expire_watch_hint();
    click_talk(continue_card);
    assert(brightness > 0 && !room_ui_wants_conversation_resume(conversation_generation));
    click_talk(continue_card);
    assert(room_ui_watch_resume(&roster, view, reader_epoch, conversation_generation) == ESP_OK);
    assert(visible_watch_text("Project notes") && lv_obj_get_scroll_y(scrolled) == scroll_y);
    assert(agent_selections == selections && talk_starts == starts);
    assert(room_ui_watch_menu("home") == ESP_OK);
    context = (room_conversation_context_t){0};
    room_ui_store_conversation_context(&context);
    assert(visible_watch_text("Ready when you are") && visible_watch_text("Builder"));
    target = (room_ui_talk_target_t){0};
    room_ui_store_talk_target(&target);
    assert(room_ui_watch_menu("conversations") == ESP_OK);
    assert(room_ui_watch_resume(&roster, view, reader_epoch, conversation_generation) == ESP_OK);
    unsigned requests = agent_requests;
    assert(room_ui_watch_menu("menu") == ESP_OK);
    assert(!room_ui_wants_conversations() && conversation_action == ROOM_CONVERSATIONS_SUSPEND);
    assert(visible_watch_text(LV_SYMBOL_ENVELOPE "  Conversations"));
    if (path) { snprintf(output, sizeof(output), "%s-resume-menu.ppm", path); write_frame(output); }
    lv_obj_t *resume = lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_ENVELOPE "  Conversations"));
    lv_area_t menu_area;
    lv_obj_get_coords(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_SETTINGS "  Settings")), &menu_area);
    assert(menu_area.y2 < 432 && !visible_watch_text("Start Talk"));
    click_talk(resume);
    assert(conversation_action == ROOM_CONVERSATIONS_RESUME && !room_ui_wants_conversations());
    unsigned resume_generation = conversation_generation;
    assert(room_ui_wants_conversation_resume(resume_generation));
    room_ui_conversations_failed(resume_generation);
    assert(visible_watch_text("Reader unavailable.\n\nRetrying...\nYou can return Home."));
    deny_display = true;
    assert(room_ui_watch_resume(&roster, view, reader_epoch, resume_generation) == ESP_ERR_TIMEOUT);
    deny_display = false;
    unsigned stale_epoch = reader_epoch++;
    assert(room_ui_watch_resume(&roster, view, stale_epoch, resume_generation) == ESP_ERR_INVALID_STATE);
    assert(room_ui_wants_conversation_resume(resume_generation));
    assert(room_ui_watch_resume(&roster, view, reader_epoch, resume_generation) == ESP_OK);
    assert(room_ui_wants_conversations() && !room_ui_wants_conversation_resume(resume_generation));
    assert(visible_watch_text("Project notes") && lv_obj_get_scroll_y(scrolled) == scroll_y);
    assert(agent_requests == requests && agent_selections == selections && talk_starts == starts);
    if (path) { snprintf(output, sizeof(output), "%s-resumed-preview.ppm", path); write_frame(output); }
    lv_obj_t *back = lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LEFT " Chats"));
    deny_display = true;
    lv_obj_send_event(back, LV_EVENT_PRESSED, NULL);
    lv_obj_send_event(back, LV_EVENT_SHORT_CLICKED, NULL);
    lv_obj_send_event(back, LV_EVENT_PRESSED, NULL);
    lv_obj_send_event(back, LV_EVENT_SHORT_CLICKED, NULL);
    assert(room_ui_wants_conversations());
    lv_obj_send_event(back, LV_EVENT_PRESSED, NULL);
    deny_display = false;
    room_ui_refresh();
    lv_obj_send_event(back, LV_EVENT_SHORT_CLICKED, NULL);
    assert(room_ui_wants_conversations());
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Planning a trip")));
    touch_point = (lv_point_t){180, 250}; touch_state = LV_INDEV_STATE_PRESSED;
    lv_indev_read(touchscreen); lv_tick_inc(40);
    touch_point.y = 150; lv_indev_read(touchscreen); lv_tick_inc(40);
    lv_obj_t *list_scrolled = lv_indev_get_scroll_obj(touchscreen);
    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen);
    for (unsigned i = 0; i < 30; ++i) { lv_tick_inc(20); lv_timer_handler(); }
    assert(list_scrolled != NULL && lv_obj_get_scroll_y(list_scrolled) > 0);
    scroll_y = lv_obj_get_scroll_y(list_scrolled);
    // An edge bounce resumes at the nearest valid position in the taller list.
    int32_t scroll_bottom = lv_obj_get_scroll_bottom(list_scrolled);
    if (scroll_bottom < 0) scroll_y += scroll_bottom;
    assert(room_ui_watch_menu("menu") == ESP_OK);
    assert(room_ui_watch_menu("conversations") == ESP_OK);
    assert(room_ui_watch_resume(&roster, view, reader_epoch, conversation_generation) == ESP_OK);
    assert(visible_watch_text(LV_SYMBOL_LEFT " Agent") && lv_obj_get_scroll_y(list_scrolled) == scroll_y);
    if (path) { snprintf(output, sizeof(output), "%s-resumed-list.ppm", path); write_frame(output); }
    roster.state = ROOM_AGENTS_LOADING;
    room_ui_store_agents(&roster);
    deny_display = true;
    roster.state = ROOM_AGENTS_READY;
    room_ui_store_agents(&roster);
    deny_display = false;
    assert(room_ui_watch_reader(view, true, conversation_generation) == ESP_ERR_INVALID_STATE);
    room_ui_refresh();
    assert(room_ui_watch_reader(view, true, conversation_generation) == ESP_OK);
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LEFT " Chats")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_RIGHT)));
    assert(conversation_action == ROOM_CONVERSATIONS_LOAD && conversation_value == ESP_OPENCLAW_DIRECTORY_PAGE_SIZE);
    view->state = view->preview_state = ROOM_AGENTS_OFFLINE;
    ++view->revision;
    memset(&view->page, 0, sizeof(view->page));
    memset(&view->preview, 0, sizeof(view->preview));
    room_ui_store_conversations(view, conversation_generation);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Gateway offline\n\nReconnect, then choose the agent again.")));
    click_talk(lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LEFT " Agent")));
    assert(!room_ui_wants_conversations());
    assert(conversation_action == ROOM_CONVERSATIONS_CLOSE);
    assert(lv_obj_is_visible(find_text(lv_layer_top(), "Agent ID\nfox")));
    assert(agent_selections == selections && talk_starts == starts);
    assert(room_ui_watch_menu("home") == ESP_OK);
    room_ui_store_conversations(view, conversation_generation);
    assert(!room_ui_wants_conversations());
    assert(room_ui_watch_reader(view, true, conversation_generation) == ESP_ERR_INVALID_STATE);
    assert(room_ui_watch_menu("conversations") == ESP_OK);
    resume_generation = conversation_generation;
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(room_ui_watch_resume(&roster, view, reader_epoch, resume_generation) == ESP_ERR_INVALID_STATE);
    assert(!room_ui_wants_conversations());
    assert(room_ui_watch_menu("conversations") == ESP_OK);
    resume_generation = conversation_generation;
    assert(room_diagnostics_open() == ESP_OK);
    assert(!room_ui_wants_conversation_resume(resume_generation));
    assert(room_ui_watch_resume(&roster, view, reader_epoch, resume_generation) == ESP_ERR_INVALID_STATE);
    room_diagnostics_close();
    assert(visible_watch_text("Menu"));
    assert(room_ui_watch_menu("conversations") == ESP_OK);
    resume_generation = conversation_generation;
    requests = agent_requests;
    assert(room_ui_watch_resume(NULL, NULL, 0, resume_generation) == ESP_OK);
    assert(display_depth == 0);
    assert(visible_watch_text("Agents") && agent_requests == requests + 1);
    assert(agent_selections == selections && talk_starts == starts);
    requests = agent_requests;
    assert(room_ui_watch_menu("conversations") == ESP_OK);
    assert(agent_requests == requests && conversation_action == ROOM_CONVERSATIONS_RESUME);
    assert(room_ui_watch_menu("home") == ESP_OK);
    free(view);
    puts("watch conversations: read, resume, retained scroll, cancellation, stale owner, paging and Back passed");
}

static void creation_snapshot(const char *base, const char *state)
{
    if (base == NULL) return;
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s.creation-%s.ppm", base, state) < (int)sizeof(path));
    snapshot_content(path, false);
}

static void check_watch_creation(const char *path)
{
    assert(room_ui_watch_menu("agents") == ESP_OK);
    room_agents_snapshot_t roster = {.state = ROOM_AGENTS_READY, .revision = 80,
        .page = {.count = 1, .total = 1}};
    strcpy(roster.page.agents[0].id, "fox");
    strcpy(roster.page.agents[0].name, "Kitsune");
    room_ui_store_agents(&roster);
    room_conversations_snapshot_t *view = calloc(1, sizeof(*view));
    assert(view != NULL);
    view->agent = roster.page.agents[0];
    view->state = ROOM_AGENTS_EMPTY;
    view->revision = 1;
    unsigned generation = conversation_generation + 1;
    assert(room_ui_watch_reader(view, false, generation) == ESP_OK);
    unsigned selections = agent_selections, starts = talk_starts, requests = conversation_requests;
    assert(visible_watch_text("No conversations yet."));
    creation_snapshot(path, "empty");
    lv_obj_t *new_chat = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_PLUS "  New chat"));
    assert(room_board_display_brightness_set(0) == ESP_OK);
    click_talk(new_chat);
    assert(brightness > 0 && conversation_requests == requests);
    click_talk(new_chat);
    assert(conversation_action == ROOM_CONVERSATIONS_NEW && conversation_revision == 1);
    assert(conversation_requests == requests + 1 && conversation_generation == generation);

    view->creation = (room_creation_snapshot_t){.state = ROOM_CREATION_REVIEW, .revision = 1,
        .conversation_revision = view->revision, .agent = view->agent};
    strcpy(view->creation.detail, "Enable voice actions using USB setup to create chats. No message is sent.");
    room_ui_store_conversations(view, generation);
    lv_obj_t *create = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Create empty conversation"));
    assert(lv_obj_has_state(create, LV_STATE_DISABLED));
    creation_snapshot(path, "access-needed");
    requests = conversation_requests;
    click_talk(create);
    assert(conversation_requests == requests);
    view->creation.can_create = true;
    strcpy(view->creation.detail, "Creates an empty chat. No message is sent.");
    room_ui_store_conversations(view, generation);
    assert(!lv_obj_has_state(create, LV_STATE_DISABLED));
    creation_snapshot(path, "review");

    // A capability change fences the held Create even without a new revision or a repaint.
    touch_talk(create, true);
    view->creation.can_create = false;
    deny_display = true;
    room_ui_store_conversations(view, generation);
    touch_talk(create, false);
    assert(conversation_requests == requests);
    deny_display = false;
    view->creation.can_create = true;
    room_ui_store_conversations(view, generation);
    room_ui_refresh();

    lv_obj_t *review_text = find_visible_text(lv_layer_top(),
        "Kitsune\n\nCreates an empty chat. No message is sent.\n\nAgent ID\nfox");
    assert(review_text != NULL);
    lv_obj_t *scroll = lv_obj_get_parent(review_text);
    memset(view->creation.agent.name, 'W', sizeof(view->creation.agent.name) - 1);
    view->creation.agent.name[sizeof(view->creation.agent.name) - 1] = '\0';
    memset(view->creation.agent.id, 'W', sizeof(view->creation.agent.id) - 1);
    view->creation.agent.id[sizeof(view->creation.agent.id) - 1] = '\0';
    memset(view->creation.detail, 'W', sizeof(view->creation.detail) - 1);
    view->creation.detail[sizeof(view->creation.detail) - 1] = '\0';
    room_ui_store_conversations(view, generation);
    lv_obj_update_layout(lv_layer_top());
    assert(lv_obj_get_scroll_bottom(scroll) > 0);
    creation_snapshot(path, "review-wide");
    touch_point = (lv_point_t){180, 265}; touch_state = LV_INDEV_STATE_PRESSED;
    lv_indev_read(touchscreen); lv_tick_inc(40);
    touch_point.y = 145; lv_indev_read(touchscreen); lv_tick_inc(40);
    touch_state = LV_INDEV_STATE_RELEASED; lv_indev_read(touchscreen); lv_tick_inc(40);
    assert(lv_obj_get_scroll_y(scroll) > 0 && conversation_requests == requests);
    creation_snapshot(path, "review-scrolled");
    view->creation.agent = view->agent;
    strcpy(view->creation.detail, "Creates an empty chat. No message is sent.");
    room_ui_store_conversations(view, generation);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Chats")));
    assert(conversation_action == ROOM_CONVERSATIONS_DISMISS_CREATION && conversation_revision == 1);
    assert(visible_watch_text("No conversations yet."));
    view->creation = (room_creation_snapshot_t){0};
    room_ui_store_conversations(view, generation);
    click_talk(new_chat);
    assert(conversation_action == ROOM_CONVERSATIONS_NEW);
    view->creation = (room_creation_snapshot_t){.state = ROOM_CREATION_REVIEW, .revision = 2,
        .conversation_revision = view->revision, .agent = view->agent, .can_create = true};
    strcpy(view->creation.detail, "Creates an empty chat. No message is sent.");
    room_ui_store_conversations(view, generation);
    click_talk(create);
    assert(conversation_action == ROOM_CONVERSATIONS_CREATE && conversation_revision == 2);
    view->creation.state = ROOM_CREATION_CREATING;
    ++view->creation.revision;
    view->creation.can_create = false;
    strcpy(view->creation.detail, "Creating an empty conversation.");
    room_ui_store_conversations(view, generation);
    assert(visible_watch_text("Creating chat"));
    creation_snapshot(path, "creating");
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Chats")));
    assert(conversation_action == ROOM_CONVERSATIONS_DISMISS_CREATION && conversation_revision == 3);
    requests = conversation_requests;
    click_talk(new_chat);
    assert(conversation_requests == requests && visible_watch_text("Creating chat"));

    view->creation.state = ROOM_CREATION_UNKNOWN;
    ++view->creation.revision;
    strcpy(view->creation.detail, "Outcome unknown. Check Chats before creating another.");
    room_ui_store_conversations(view, generation);
    assert(visible_watch_text("Unknown") && !visible_watch_text("Review again"));
    creation_snapshot(path, "unknown");
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Chats")));
    assert(conversation_action == ROOM_CONVERSATIONS_DISMISS_CREATION);
    click_talk(new_chat);
    assert(conversation_action == ROOM_CONVERSATIONS_NEW);
    view->creation.state = ROOM_CREATION_FAILED;
    ++view->creation.revision;
    strcpy(view->creation.detail, "Could not queue. Review and try again.");
    room_ui_store_conversations(view, generation);
    creation_snapshot(path, "failed");
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Review again")));
    assert(conversation_action == ROOM_CONVERSATIONS_NEW && conversation_revision == view->revision);

    view->creation.state = ROOM_CREATION_CREATED;
    ++view->creation.revision;
    view->creation.can_open = true;
    strcpy(view->creation.detail, "Created. Open it to read the conversation.");
    room_ui_store_conversations(view, generation);
    lv_obj_t *open = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Open conversation"));
    creation_snapshot(path, "created");
    requests = conversation_requests;
    touch_talk(open, true);
    view->creation.can_open = false;
    strcpy(view->creation.detail, "Created. Reconnect and refresh Chats to find the conversation.");
    deny_display = true;
    room_ui_store_conversations(view, generation);
    touch_talk(open, false);
    deny_display = false;
    room_ui_refresh();
    assert(conversation_requests == requests && lv_obj_has_state(open, LV_STATE_DISABLED));
    creation_snapshot(path, "created-unavailable");
    view->creation.can_open = true;
    strcpy(view->creation.detail, "Created. Open it to read the conversation.");
    room_ui_store_conversations(view, generation);
    click_talk(open);
    assert(conversation_action == ROOM_CONVERSATIONS_OPEN_CREATED && conversation_revision == view->creation.revision);
    assert(visible_watch_text("Chat created"));
    ++view->revision;
    ++view->preview_revision;
    view->state = ROOM_AGENTS_READY;
    view->page.count = 1;
    strcpy(view->page.sessions[0].title, "New conversation");
    view->preview_state = ROOM_AGENTS_LOADING;
    room_ui_store_conversations(view, generation);
    assert(visible_watch_text("New conversation") && visible_watch_text("Loading..."));
    view->preview_state = ROOM_AGENTS_READY;
    view->preview.status = ESP_OPENCLAW_PREVIEW_EMPTY;
    room_ui_store_conversations(view, generation);
    assert(visible_watch_text("No messages yet."));
    creation_snapshot(path, "opened");
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Chats")));
    assert(visible_watch_text(LV_SYMBOL_PLUS "  New chat"));
    click_talk(new_chat);
    assert(conversation_action == ROOM_CONVERSATIONS_NEW && conversation_revision == view->revision);
    assert(agent_selections == selections && talk_starts == starts);
    assert(room_ui_watch_menu("home") == ESP_OK);
    free(view);
    puts("watch creation: explicit create, permission and revision fencing, scroll, retained outcomes and confirmed Open passed");
}

static void check_watch_home_gesture(void)
{
    esp_openclaw_node_handle_t node = (esp_openclaw_node_handle_t)(uintptr_t)1;
    assert(room_face_register_node_commands(node) == ESP_OK);
    expire_watch_hint();
    assert(face_gesture && brightness == 0);
    const char params[] = "{\"name\":\"nod\"}";
    char *payload = NULL;
    esp_openclaw_node_error_t error = {0};
    assert(face_gesture(node, NULL, params, sizeof(params) - 1, &payload, &error) == ESP_OK);
    assert(brightness == 40);
    assert(payload && strstr(payload, "\"played\":true"));
    free(payload);
    room_ui_set(ROOM_UI_IDLE, NULL);
}

static void check_devices(const char *path, bool tab5)
{
    const char *local_name = tab5 ? "This Tab5" : "This Watch";
    const char *local_action = tab5 ? LV_SYMBOL_HOME "  This Tab5" : LV_SYMBOL_HOME "  This Watch";
    const char *offline = tab5 ? "Device list offline.\nThis Tab5 still works." : "Gateway offline.\nThis Watch still works.";
    if (tab5) {
        room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
            .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
        room_ui_store_facts(&facts);
    }
    unsigned starts = talk_starts, stops = talk_stops, selections = agent_selections;
    assert(room_ui_watch_menu("devices") == ESP_OK);
    assert(device_open && room_ui_wants_devices());
    assert(visible_watch_text("Finding your devices..."));
    if (!tab5) assert(watch_status_pixels(284, 307) > 0);
    lv_obj_t *refresh = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_REFRESH " Refresh"));
    unsigned requests = device_requests;
    click_talk(refresh);
    assert(device_requests == requests);
    esp_openclaw_devices_snapshot_t view = {.state = ESP_OPENCLAW_DEVICES_READY, .revision = 1, .count = 4};
    const char *names[] = {"Studio Dial", "Kitchen speaker", "Desk display", "Pocket node"};
    for (size_t i = 0; i < view.count; ++i) {
        snprintf(view.devices[i].id, sizeof(view.devices[i].id), "node-%u", (unsigned)i);
        snprintf(view.devices[i].name, sizeof(view.devices[i].name), "%s", names[i]);
    }
    strcpy(view.devices[0].model, "M5Stack Dial");
    view.devices[0].connected_known = view.devices[0].connected = true;
    view.devices[0].paired_known = view.devices[0].paired = true;
    room_ui_store_devices(&view, device_generation);
    assert(visible_watch_text("1-3 / 4") && visible_watch_text("Studio Dial"));
    assert(!visible_watch_text("Pocket node"));
    lv_obj_t *row = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Studio Dial"));
    lv_area_t area;
    lv_obj_get_coords(row, &area);
    if (tab5) assert(lv_obj_get_height(row) >= 96 && area.x1 >= 160 && area.x2 < 1120 && area.y1 >= 320 && area.y2 < 544);
    else assert(lv_obj_get_height(row) >= 44 && area.x1 >= 26 && area.x2 < 342 && area.y2 < 376);
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-devices.ppm", path);
        write_frame(output);
    }
    if (tab5) {
        lv_obj_t *third = lv_obj_get_parent(find_text(lv_layer_top(), "Desk display"));
        lv_obj_scroll_to_view(third, LV_ANIM_OFF);
        lv_obj_update_layout(lv_layer_top());
        assert(lv_obj_get_height(third) >= 96);
        lv_obj_scroll_to_view(row, LV_ANIM_OFF);
    }
    click_talk(row);
    assert(visible_watch_text("Model: M5Stack Dial") && visible_watch_text("Connection: Online"));
    assert(visible_watch_text("Pairing: Paired") && !visible_watch_text("Use for next Talk"));
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-device-detail.ppm", path);
        write_frame(output);
    }
    if (!tab5) {
        strcpy(view.devices[0].name, "Workshop controller with a long name that must remain readable");
        strcpy(view.devices[0].model, "WWWW WWWW WWWW WWWW WWWW WWWW WWWW WWWW WWWW WWWW WWWW WWWW WWWW");
        room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
            .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_ACTIVE};
        room_ui_store_facts(&facts);
        openclaw_reading_set_size(OPENCLAW_READING_LARGE);
        ++view.revision;
        room_ui_store_devices(&view, device_generation);
        lv_obj_t *name = find_visible_text(lv_layer_top(), view.devices[0].name);
        char model_text[96];
        snprintf(model_text, sizeof(model_text), "Model: %s", view.devices[0].model);
        lv_obj_t *model = find_visible_text(lv_layer_top(), model_text);
        assert(name && model);
        if (path) {
            char output[1024];
            snprintf(output, sizeof(output), "%s-device-long-detail.ppm", path);
            write_frame(output);
        }
        lv_point_t last;
        lv_label_get_letter_pos(name, strlen(view.devices[0].name) - 1, &last);
        assert(last.y + openclaw_reading_font()->line_height <= lv_obj_get_height(name));
        assert(lv_obj_get_style_text_font(model, 0) == openclaw_reading_font());
        assert(lv_label_get_long_mode(model) == LV_LABEL_LONG_WRAP);
        lv_obj_t *body = lv_obj_get_parent(name);
        assert(lv_obj_is_scrollable(body));
        assert(lv_obj_get_scroll_bottom(body) > 0 && lv_obj_get_scroll_top(body) == 0);
        lv_obj_t *pairing = find_visible_text(lv_layer_top(), "Pairing: Paired");
        lv_obj_scroll_to_view(pairing, LV_ANIM_OFF);
        lv_obj_update_layout(body);
        assert(lv_obj_get_scroll_top(body) > 0);
        lv_area_t viewport, bounds;
        lv_obj_get_coords(body, &viewport);
        lv_obj_get_coords(pairing, &bounds);
        assert(bounds.y1 >= viewport.y1 && bounds.y2 <= viewport.y2);
        lv_obj_t *call = find_visible_text(lv_layer_top(), "Return to call");
        assert(call);
        lv_obj_get_coords(lv_obj_get_parent(call), &bounds);
        assert(viewport.y2 < bounds.y1);
        if (path) {
            char output[1024];
            snprintf(output, sizeof(output), "%s-device-long-detail-scrolled.ppm", path);
            write_frame(output);
        }
        openclaw_reading_set_size(OPENCLAW_READING_STANDARD);
        facts.talk = ROOM_UI_TALK_READY;
        room_ui_store_facts(&facts);
    }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Devices")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_RIGHT)));
    assert(visible_watch_text("4-4 / 4") && visible_watch_text("Pocket node"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Pocket node")));
    assert(visible_watch_text("Model: Unknown") && visible_watch_text("Connection: Unknown"));
    assert(visible_watch_text("Pairing: Unknown"));
    view.devices[3].connected_known = view.devices[3].paired_known = true;
    ++view.revision;
    room_ui_store_devices(&view, device_generation);
    assert(visible_watch_text("Connection: Offline") && visible_watch_text("Pairing: Not paired"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Devices")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT)));
    assert(visible_watch_text("1-3 / 4"));

    // Neither a repaint nor a blocked display can transfer a held tap to a new node.
    touch_talk(row, true);
    ++view.revision;
    strcpy(view.devices[0].id, "replacement");
    strcpy(view.devices[0].name, "Replacement");
    room_ui_store_devices(&view, device_generation);
    touch_talk(row, false);
    assert(visible_watch_text("Devices") && !visible_watch_text("Model: M5Stack Dial"));
    touch_talk(row, true);
    deny_display = true;
    view.state = ESP_OPENCLAW_DEVICES_OFFLINE;
    ++view.revision;
    room_ui_store_devices(&view, device_generation);
    touch_talk(row, false);
    deny_display = false;
    room_ui_refresh();
    assert(visible_watch_text(offline));
    if (path && tab5) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-devices-offline.ppm", path);
        write_frame(output);
    }
    const struct { esp_openclaw_devices_state_t state; const char *text; } failures[] = {
        {ESP_OPENCLAW_DEVICES_EMPTY, "No Gateway devices yet.\nPair a device to see it here."},
        {ESP_OPENCLAW_DEVICES_TIMEOUT, "Gateway did not reply.\nTap Refresh to try again."},
        {ESP_OPENCLAW_DEVICES_TOO_LARGE, "Too many devices for this view.\nOpen the mobile app."},
        {ESP_OPENCLAW_DEVICES_ERROR, "Devices unavailable.\nTap Refresh to try again."},
        {ESP_OPENCLAW_DEVICES_IDLE, "Devices paused.\nTap Refresh to load."},
    };
    for (size_t i = 0; i < sizeof(failures) / sizeof(*failures); ++i) {
        view.state = failures[i].state;
        ++view.revision;
        room_ui_store_devices(&view, device_generation);
        assert(visible_watch_text(failures[i].text));
    }
    unsigned old_generation = device_generation;
    click_talk(refresh);
    assert(device_open && device_generation != old_generation && visible_watch_text("Finding your devices..."));
    view.state = ESP_OPENCLAW_DEVICES_READY;
    ++view.revision;
    room_ui_store_devices(&view, old_generation);
    assert(visible_watch_text("Finding your devices...") && !visible_watch_text("Replacement"));
    room_ui_store_devices(&view, device_generation);
    assert(visible_watch_text("Replacement"));
    view.state = ESP_OPENCLAW_DEVICES_OFFLINE;
    ++view.revision;
    room_ui_store_devices(&view, device_generation);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), local_action)));
    assert(!device_open && !room_ui_wants_devices() && visible_watch_text(local_name));
    room_ui_store_devices(&view, old_generation);
    assert(visible_watch_text(local_name));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Devices")));
    assert(device_open && visible_watch_text("Finding your devices..."));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Menu")));
    assert(!device_open && !room_ui_wants_devices() &&
        visible_watch_text(tab5 ? LV_SYMBOL_LEFT " Home" : "Menu"));
    assert(starts == talk_starts && stops == talk_stops && selections == agent_selections);
}

static void check_watch_display_settings(const char *path)
{
    wifi_status = (esp_openclaw_node_wifi_status_t){.connected = true, .has_saved_network = true, .ssid = "Studio Wi-Fi"};
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_ACTIVE};
    unsigned starts = talk_starts, stops = talk_stops, selections = agent_selections;
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("menu") == ESP_OK);
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-local-menu.ppm", path);
        write_frame(output);
    }
    lv_obj_t *devices = find_visible_text(lv_layer_top(), LV_SYMBOL_CHARGE "  Devices");
    assert(devices != NULL && lv_obj_is_visible(devices));
    click_talk(lv_obj_get_parent(devices));
    assert(visible_watch_text("Devices"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_HOME "  This Watch")));
    assert(visible_watch_text("This Watch"));
    const char *controls[] = {LV_SYMBOL_IMAGE "  Display", LV_SYMBOL_WIFI "  Connection", LV_SYMBOL_SETTINGS "  Device status"};
    for (unsigned i = 0; i < 3; ++i) {
        lv_obj_t *control = lv_obj_get_parent(find_visible_text(lv_layer_top(), controls[i]));
        lv_area_t area;
        lv_obj_get_coords(control, &area);
        assert(lv_obj_get_height(control) >= 44 && area.x1 >= 26 && area.x2 < 342 && area.y2 < 376);
    }
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-local-device.ppm", path);
        write_frame(output);
    }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_WIFI "  Connection")));
    assert(find_visible_fragment(lv_layer_top(), "Wi-Fi connected"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " This Watch")));
    assert(visible_watch_text("This Watch"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_SETTINGS "  Device status")));
    assert(room_diagnostics_is_open());
    room_diagnostics_close();
    assert(visible_watch_text("This Watch"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Display")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Brightness")));
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "80%")) && brightness == 80);
    lv_obj_t *minus = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_MINUS "  5%"));
    lv_obj_t *plus = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_PLUS "  5%"));
    click_talk(minus);
    assert(brightness == 75 && lv_obj_is_visible(find_visible_text(lv_layer_top(), "75%")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Display")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " This Watch")));
    assert(visible_watch_text("This Watch"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Devices")));
    assert(visible_watch_text("Devices"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(room_ui_watch_menu("settings") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Display")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Brightness")));
    assert(visible_watch_text("75%") && brightness == 75);
    fail_brightness = true;
    assert(room_ui_watch_brightness(50) == ESP_ERR_TIMEOUT && brightness == 75);
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "Couldn't change. Try again.")));
    fail_brightness = false;
    assert(room_ui_watch_brightness(50) == ESP_OK && brightness == 50);
    assert(!visible_watch_text("Couldn't change. Try again."));
    assert(room_ui_camera_indicator_begin() == ESP_OK);
    assert(room_ui_watch_brightness(10) == ESP_OK && brightness == 40);
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "10%")));
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "Camera needs at least 40%")));
    assert(room_ui_apply_display_brightness(0) == ESP_OK && brightness == 40);
    room_ui_camera_indicator_end();
    assert(brightness == 10);
    click_talk(minus);
    assert(brightness == 10);
    assert(room_ui_watch_brightness(100) == ESP_OK);
    click_talk(plus);
    assert(brightness == 100);
    assert(room_ui_watch_brightness(10) == ESP_OK);
    // Canvas writers and diagnostics use the same accepted preference.
    canvas_active = true;
    assert(room_ui_apply_display_brightness(80) == ESP_OK && brightness == 10);
    room_ui_refresh();
    canvas_active = false;
    room_ui_refresh();
    assert(room_diagnostics_open() == ESP_OK && brightness == 10);
    room_diagnostics_close();
    assert(brightness == 10);
    touch_talk(plus, true);
    assert(room_ui_watch_menu("home") == ESP_OK);
    touch_talk(plus, false);
    assert(brightness == 10);
    expire_watch_hint();
    room_ui_show_face_hint(10000);
    assert(brightness == 10);
    expire_watch_hint();
    assert(room_ui_watch_brightness(45) == ESP_OK && brightness == 0);
    assert(room_ui_watch_menu("brightness") == ESP_OK && brightness == 45);
    // A newer accepted setting consumes an already-held old button press.
    touch_talk(plus, true);
    assert(room_ui_watch_brightness(55) == ESP_OK && brightness == 55);
    touch_talk(plus, false);
    assert(brightness == 55);
    deny_display = true;
    assert(room_ui_watch_brightness(20) == ESP_ERR_TIMEOUT);
    deny_display = false;
    fire_timer("ui_repaint");
    assert(brightness == 55);
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "Couldn't change. Try again.")));
    deny_display = true;
    room_ui_refresh();
    deny_display = false;
    assert(room_ui_watch_brightness(65) == ESP_OK);
    fire_timer("ui_repaint");
    assert(brightness == 65);
    assert(!visible_watch_text("Couldn't change. Try again."));
    assert(room_ui_watch_brightness(0) == ESP_ERR_INVALID_ARG && brightness == 65);
    wifi_status.connected = false;
    facts.wifi = ROOM_UI_WIFI_OFFLINE;
    facts.gateway = ROOM_UI_GATEWAY_OFFLINE;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "65%")));
    assert(room_ui_watch_menu("devices") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_HOME "  This Watch")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Display")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Brightness")));
    assert(visible_watch_text("65%"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Display")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " This Watch")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_WIFI "  Connection")));
    assert(find_visible_fragment(lv_layer_top(), "Wi-Fi offline"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " This Watch")));
    lv_obj_t *display_button = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Display"));
    touch_talk(display_button, true);
    assert(room_ui_watch_menu("home") == ESP_OK);
    touch_talk(display_button, false);
    assert(lv_obj_is_visible(watch_menu_button));
    assert(room_ui_watch_menu("settings") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Display")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Brightness")));
    assert(talk_starts == starts && talk_stops == stops && agent_selections == selections);
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-display.ppm", path);
        write_frame(output);
    }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Display")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Settings")));
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "Settings")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Menu")));
    assert(lv_obj_is_visible(find_visible_text(lv_layer_top(), "Menu")));
    assert(room_ui_watch_menu("home") == ESP_OK);
    expire_watch_hint();
    puts("watch display: accepted writes, failures, camera floor, sleep, stale presses and offline navigation passed");
}

static unsigned messaging_requests, messaging_revision;
static void request_messaging(unsigned revision)
{
    assert(critical_depth == 0);
    ++messaging_requests;
    messaging_revision = revision;
}

static void messaging_snapshot(const char *path, const char *state)
{
    if (path == NULL) return;
    char output[1024];
    snprintf(output, sizeof(output), "%s-messaging-%s.ppm", path, state);
    write_frame(output);
}

static void check_watch_messaging(const char *path)
{
    unsigned starts = talk_starts, stops = talk_stops, selections = agent_selections;
    room_ui_set_messaging_handler(request_messaging);
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_messaging_snapshot_t access = {.state = ROOM_MESSAGING_REQUIRED,
        .revision = 42, .connected = true, .can_request = true};
    room_ui_store_messaging(&access);
    assert(room_ui_watch_menu("settings") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_ENVELOPE "  Messaging")));
    assert(visible_watch_text("Messaging off"));
    lv_obj_t *request = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Request access"));
    lv_area_t area;
    lv_obj_get_coords(request, &area);
    assert(area.x1 >= 26 && area.x2 < 342 && area.y2 < 376 && lv_obj_get_height(request) >= 44);
    messaging_snapshot(path, "required");
    assert(room_ui_apply_display_brightness(0) == ESP_OK);
    click_talk(request);
    assert(messaging_requests == 0 && brightness > 0);
    click_talk(request);
    assert(messaging_requests == 1 && messaging_revision == 42);
    click_talk(request);
    assert(messaging_requests == 1);
    access.state = ROOM_MESSAGING_WAITING; access.revision = 43; access.can_request = false; access.busy = true;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Awaiting approval") && !visible_watch_text("Start Talk"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(!visible_watch_text("Start Talk"));
    assert(room_ui_watch_menu("call") == ESP_OK);
    assert(visible_watch_text("Talk unavailable") && !visible_watch_text("Start Talk"));
    assert(room_ui_watch_menu("messaging") == ESP_OK);
    messaging_snapshot(path, "waiting");
    // A timed-out RPC retains connection ownership until its callback is drained.
    access.state = ROOM_MESSAGING_EXPIRED; ++access.revision;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Request expired") && !visible_watch_text("Talk unavailable"));
    assert(!visible_watch_text("Start Talk"));
    access.state = ROOM_MESSAGING_ERROR; ++access.revision;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Couldn't enable messaging") && !visible_watch_text("Start Talk"));
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(!visible_watch_text("Start Talk"));
    assert(room_ui_watch_menu("call") == ESP_OK);
    assert(visible_watch_text("Talk unavailable") && !visible_watch_text("Start Talk"));
    access.busy = false; access.can_request = true;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Start call"));
    assert(room_ui_watch_menu("messaging") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Settings")));
    assert(visible_watch_text("Settings"));
    access.state = ROOM_MESSAGING_READY; access.revision = 44; access.busy = false;
    room_ui_store_messaging(&access);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_ENVELOPE "  Messaging")));
    assert(visible_watch_text("Messaging enabled") && !visible_watch_text("Request access"));
    messaging_snapshot(path, "enabled");
    access.state = ROOM_MESSAGING_REQUIRED; access.revision = 45; access.can_request = true;
    room_ui_store_messaging(&access);
    touch_talk(request, true);
    ++access.revision;
    room_ui_store_messaging(&access);
    touch_talk(request, false);
    assert(messaging_requests == 1);
    // Admission can change without an approval revision (for example, Talk starts).
    touch_talk(request, true);
    access.can_request = false;
    room_ui_store_messaging(&access);
    access.can_request = true;
    room_ui_store_messaging(&access);
    touch_talk(request, false);
    assert(messaging_requests == 1);
    touch_talk(request, true);
    assert(room_diagnostics_open() == ESP_OK);
    room_diagnostics_close();
    touch_talk(request, false);
    assert(messaging_requests == 1);
    touch_talk(request, true);
    assert(room_ui_watch_menu("home") == ESP_OK);
    touch_talk(request, false);
    assert(messaging_requests == 1);
    assert(room_ui_watch_menu("devices") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_HOME "  This Watch")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_ENVELOPE "  Messaging")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " This Watch")));
    assert(visible_watch_text("This Watch"));
    assert(room_ui_watch_menu("messaging") == ESP_OK);
    access.can_request = false; access.connected = false;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Connect to your Gateway before requesting access."));
    click_talk(request);
    assert(messaging_requests == 1);
    messaging_snapshot(path, "offline");
    access.state = ROOM_MESSAGING_CONNECTING; ++access.revision;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Connecting") && visible_watch_text("Connecting..."));
    messaging_snapshot(path, "connecting");
    access.state = ROOM_MESSAGING_ERROR; ++access.revision; access.can_request = true;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Couldn't enable messaging"));
    messaging_snapshot(path, "error");
    click_talk(request);
    assert(messaging_requests == 2 && messaging_revision == access.revision);
    access.state = ROOM_MESSAGING_REJECTED; ++access.revision; access.connected = true;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Request declined") && visible_watch_text("Try again"));
    access.state = ROOM_MESSAGING_EXPIRED; ++access.revision;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Request expired"));
    assert(talk_starts == starts && talk_stops == stops && agent_selections == selections);
    assert(room_ui_watch_menu("home") == ESP_OK);
    puts("watch messaging: approval states, wake, duplicate and stale presses, retry, and parent navigation passed");
}

static unsigned voice_begins, voice_finishes, voice_cancels, voice_sends;
static uint32_t voice_request_generation;
static void voice_action(room_voice_action_t action, uint32_t generation, uint64_t revision, uint64_t owner, const char *text)
{
    (void)text;
    assert(critical_depth == 0);
    voice_request_generation = generation;
    if (action == ROOM_VOICE_BEGIN) {
        assert(revision == 42 && owner == 7);
        ++voice_begins;
    } else if (action == ROOM_VOICE_SEND) {
        assert(revision == 42 && owner == 7);
        ++voice_sends;
    } else if (action == ROOM_VOICE_FINISH) ++voice_finishes;
    else ++voice_cancels;
}

static room_voice_snapshot_t test_voice = {
    .state = ROOM_VOICE_READY, .recipient_revision = 42, .owner_incarnation = 7,
    .recipient = "Kitsune", .agent_id = "agent-0", .can_send = true, .text = "Turn on the reading light.",
};
static void show_voice(room_voice_state_t state)
{
    test_voice.state = state;
    test_voice.generation = voice_request_generation;
    test_voice.duration_ms = state == ROOM_VOICE_DRAFT ? 30000 : 4200;
    room_ui_store_voice(&test_voice);
    room_ui_refresh();
}
static void hold_voice(lv_obj_t *button)
{
    touch_talk(button, true);
    lv_tick_inc(260);
    lv_indev_read(touchscreen);
}
static void voice_snapshot(const char *base, const char *state)
{
    if (base == NULL) return;
    char path[1024];
    assert(snprintf(path, sizeof(path), "%s.voice-%s.ppm", base, state) < (int)sizeof(path));
    bool review = test_voice.state == ROOM_VOICE_TRANSCRIBING || test_voice.state == ROOM_VOICE_CANCELING ||
        test_voice.state == ROOM_VOICE_DRAFT || test_voice.state == ROOM_VOICE_TRANSCRIPTION_ERROR ||
        test_voice.state >= ROOM_VOICE_SENDING;
    if (review) {
        assert(!room_face_is_visible());
        room_ui_show_face_hint(10000);
        assert(!room_face_is_visible());
    }
    snapshot_content(path, !review);
}
static void check_watch_voice(const char *path)
{
    assert(room_ui_watch_menu("home") == ESP_OK);
    room_ui_set_voice_action_handler(voice_action);
    room_ui_talk_target_t target = {.revision = 42};
    room_ui_store_talk_target(&target);
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED, .gateway = ROOM_UI_GATEWAY_CONNECTED,
        .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    show_voice(ROOM_VOICE_READY);
    expire_watch_hint();
    lv_obj_t *button = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Hold to record"));
    assert(button != NULL && brightness == 0);
    click_talk(button);
    assert(voice_begins == 0 && brightness > 0); // First touch only wakes.
    click_talk(button);
    assert(voice_begins == 0); // A short tap never opens the microphone.
    voice_snapshot(path, "ready");
    hold_voice(button);
    assert(voice_begins == 1);
    show_voice(ROOM_VOICE_RECORDING);
    assert(!lv_obj_is_visible(watch_agent_button));
    fire_timer("text_hint");
    assert(brightness > 0 && visible_watch_text("Recording: 4.2 s"));
    voice_snapshot(path, "recording");
    touch_talk(button, false);
    assert(voice_finishes == 1);
    show_voice(ROOM_VOICE_TRANSCRIBING);
    assert(visible_watch_text("Transcribing") && visible_watch_text("Cancel"));
    voice_snapshot(path, "transcribing");
    show_voice(ROOM_VOICE_DRAFT);
    assert(visible_watch_text("Text draft") && visible_watch_text("Kitsune / Not sent"));
    assert(visible_watch_text("Turn on the reading light."));
    voice_snapshot(path, "draft");
    lv_obj_t *discard_button = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Discard"));
    click_talk(discard_button);
    assert(voice_cancels == 1);
    show_voice(ROOM_VOICE_READY);
    hold_voice(button);
    assert(voice_begins == 2);
    show_voice(ROOM_VOICE_DRAFT); // Duration cap while the finger is still down.
    assert(!visible_watch_text("Discard"));
    touch_talk(button, false);
    assert(voice_finishes == 1 && voice_cancels == 1 && visible_watch_text("Discard"));
    uint32_t draft_generation = test_voice.generation;
    // The capped recording release never reaches the new Send target.
    assert(voice_sends == 0);
    assert(room_ui_watch_menu("menu") == ESP_OK);
    assert(voice_request_generation == draft_generation);
    assert(voice_cancels == 2); // Leaving discards the capped draft.
    assert(room_ui_watch_menu("home") == ESP_OK);
    show_voice(ROOM_VOICE_READY);
    hold_voice(button);
    touch_point.y -= 50;
    lv_indev_read(touchscreen);
    assert(voice_cancels == 3);
    touch_talk(button, false);
    assert(voice_finishes == 1);
    show_voice(ROOM_VOICE_READY);
    hold_voice(button);
    lv_obj_send_event(button, LV_EVENT_PRESS_LOST, NULL);
    assert(voice_cancels == 4);
    touch_talk(button, false);
    show_voice(ROOM_VOICE_READY);
    hold_voice(button);
    room_diagnostics_open();
    assert(voice_cancels == 5);
    touch_talk(button, false);
    room_diagnostics_close();
    show_voice(ROOM_VOICE_READY);
    hold_voice(button);
    canvas_active = true;
    room_ui_refresh();
    assert(voice_cancels == 6);
    touch_talk(button, false);
    canvas_active = false;
    show_voice(ROOM_VOICE_READY);
    // Context changes before repaint must reject even a still-painted control.
    ++test_voice.owner_incarnation;
    room_ui_store_voice(&test_voice);
    hold_voice(button);
    assert(voice_begins == 6);
    touch_talk(button, false);
    --test_voice.owner_incarnation;
    show_voice(ROOM_VOICE_RECORDING);
    fire_timer("text_hint");
    snprintf(test_voice.detail, sizeof(test_voice.detail), "Microphone input stopped. Try again.");
    show_voice(ROOM_VOICE_ERROR);
    assert(visible_watch_text("Couldn't record") && brightness > 0);
    voice_snapshot(path, "error");
    show_voice(ROOM_VOICE_TRANSCRIPTION_ERROR);
    assert(visible_watch_text("Couldn't transcribe"));
    voice_snapshot(path, "transcription-error");
    // Review a new gesture; earlier coverage already canceled the previous generation.
    show_voice(ROOM_VOICE_READY);
    unsigned previous_begins = voice_begins;
    hold_voice(button);
    touch_talk(button, false);
    assert(voice_begins == previous_begins + 1);
    for (size_t i = 0; i < 16; ++i)
        strcat(test_voice.text, " Review every word before sending. This is a longer recorded message.");
    show_voice(ROOM_VOICE_DRAFT);
    lv_obj_t *text = find_visible_text(lv_layer_top(), test_voice.text);
    assert(text != NULL);
    lv_obj_t *viewport = lv_obj_get_parent(text);
    lv_obj_update_layout(viewport);
    unsigned begins = voice_begins, cancels = voice_cancels, finishes = voice_finishes;
    touch_point = (lv_point_t){180, 315};
    touch_state = LV_INDEV_STATE_PRESSED;
    lv_indev_read(touchscreen);
    for (int y = 300; y >= 180; y -= 20) {
        touch_point.y = y;
        lv_tick_inc(40);
        lv_indev_read(touchscreen);
    }
    touch_state = LV_INDEV_STATE_RELEASED;
    lv_indev_read(touchscreen);
    lv_tick_inc(400);
    lv_timer_handler();
    int32_t scroll = lv_obj_get_scroll_y(viewport);
    assert(scroll > 0);
    room_ui_refresh();
    assert(lv_obj_get_scroll_y(viewport) == scroll);
    assert(voice_begins == begins && voice_cancels == cancels && voice_finishes == finishes);
    lv_obj_scroll_to_y(viewport, lv_obj_get_scroll_y(viewport) + lv_obj_get_scroll_bottom(viewport), LV_ANIM_OFF);
    voice_snapshot(path, "long-draft");
    ++test_voice.generation;
    room_ui_store_voice(&test_voice);
    room_ui_refresh();
    assert(lv_obj_get_scroll_y(viewport) == 0);
    show_voice(ROOM_VOICE_TRANSCRIBING);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Cancel")));
    assert(voice_cancels == cancels + 1);
    show_voice(ROOM_VOICE_CANCELING);
    assert(lv_obj_has_state(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Canceling...")), LV_STATE_DISABLED));
    voice_snapshot(path, "canceling");
    show_voice(ROOM_VOICE_READY);
    hold_voice(button);
    touch_talk(button, false);
    strcpy(test_voice.text, "Turn on the reading light.");
    test_voice.detail[0] = '\0';
    test_voice.can_send = false;
    strcpy(test_voice.detail, "Preparing conversation...");
    show_voice(ROOM_VOICE_DRAFT);
    lv_obj_t *send_button = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Edit / Review"));
    assert(!lv_obj_has_state(send_button, LV_STATE_DISABLED));
    click_talk(send_button);
    assert(voice_sends == 0 && visible_watch_text("Write message"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Review")));
    assert(lv_obj_has_state(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Send")), LV_STATE_DISABLED));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Cancel")));
    assert(voice_sends == 0);
    voice_snapshot(path, "preparing");
    test_voice.can_send = true;
    strcpy(test_voice.detail, "Could not queue the message. Try Send again.");
    show_voice(ROOM_VOICE_DRAFT);
    assert(visible_watch_text(test_voice.detail) && visible_watch_text("Kitsune / Not sent"));
    voice_snapshot(path, "send-retry");
    test_voice.detail[0] = '\0';
    show_voice(ROOM_VOICE_DRAFT);
    // Stored context invalidates a painted Send before another frame arrives.
    ++test_voice.owner_incarnation;
    room_ui_store_voice(&test_voice);
    click_talk(send_button);
    assert(voice_sends == 0);
    --test_voice.owner_incarnation;
    show_voice(ROOM_VOICE_DRAFT);
    touch_talk(send_button, true);
    ++test_voice.recipient_revision;
    room_ui_store_voice(&test_voice);
    touch_talk(send_button, false);
    assert(voice_sends == 0);
    --test_voice.recipient_revision;
    show_voice(ROOM_VOICE_DRAFT);
    assert(room_board_display_brightness_set(0) == ESP_OK);
    click_talk(send_button);
    assert(voice_sends == 0 && brightness > 0);
    click_talk(send_button);
    assert(voice_sends == 0 && visible_watch_text("Write message"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Review")));
    room_messaging_snapshot_t ready_access = {.state = ROOM_MESSAGING_READY, .connected = true};
    room_ui_store_messaging(&ready_access);
    lv_obj_t *explicit_send = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Send"));
    click_talk(explicit_send);
    assert(voice_sends == 1);
    // A new press that starts on Send must not become navigation mid-gesture.
    touch_talk(explicit_send, true);
    strcpy(test_voice.detail, "Message accepted. Open Conversations for the reply.");
    show_voice(ROOM_VOICE_ACCEPTED);
    unsigned requests = conversation_requests;
    touch_talk(explicit_send, false);
    assert(conversation_requests == requests && voice_sends == 1);
    unsigned submitted_cancels = voice_cancels;
    assert(room_ui_watch_menu("menu") == ESP_OK);
    ++submitted_cancels; // Hiding the shared view never aborts the submitted turn.
    assert(voice_cancels == submitted_cancels);
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(visible_watch_text("Accepted"));
    voice_snapshot(path, "accepted");
    strcpy(test_voice.detail, "Waiting for the Gateway to accept this message.");
    show_voice(ROOM_VOICE_SENDING);
    assert(lv_obj_has_state(send_button, LV_STATE_DISABLED) && visible_watch_text("Sending..."));
    voice_snapshot(path, "sending");
    strcpy(test_voice.detail, "Check the conversation before sending again.");
    show_voice(ROOM_VOICE_SEND_UNKNOWN);
    assert(visible_watch_text("Check delivery") && visible_watch_text("Conversations"));
    voice_snapshot(path, "send-unknown");
    strcpy(test_voice.detail, "The turn stopped. Check the conversation for details.");
    show_voice(ROOM_VOICE_SEND_FAILED);
    voice_snapshot(path, "send-failed");
    strcpy(test_voice.detail, "This turn finished. Open Conversations to read it.");
    show_voice(ROOM_VOICE_SENT);
    voice_snapshot(path, "sent");
    click_talk(send_button);
    assert(agent_open && agent_offset == 0);
    room_agents_snapshot_t sent_roster = {.state = ROOM_AGENTS_READY, .revision = 110};
    sent_roster.page.count = 1;
    strcpy(sent_roster.page.agents[0].id, "agent-0");
    strcpy(sent_roster.page.agents[0].name, "Kitsune");
    room_ui_store_agents(&sent_roster);
    assert(conversation_action == ROOM_CONVERSATIONS_OPEN && conversation_revision == 110 &&
        strcmp(conversation_agent, "agent-0") == 0);
    assert(voice_cancels == submitted_cancels);
    assert(room_ui_watch_menu("home") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Done")));
    assert(voice_cancels == submitted_cancels + 1);
    puts("watch voice: wake, recording, review, guarded Send, delivery states and conversation routing passed");
}

static uint32_t watch_label_pixels(lv_obj_t *label)
{
    lv_refr_now(display);
    lv_area_t area;
    lv_obj_get_coords(label, &area);
    assert(area.x1 >= 0 && area.y1 >= 0 && area.x2 < width && area.y2 < height);
    uint32_t hash = 2166136261u;
    for (int y = area.y1; y <= area.y2; ++y)
        for (int x = area.x1; x <= area.x2; ++x)
            for (int byte = 0; byte < 4; ++byte)
                hash = (hash ^ frame[(y * width + x) * 4 + byte]) * 16777619u;
    return hash;
}

static void check_watch_reading_size(const char *path)
{
    unsigned starts = talk_starts, sends = voice_sends, begins = voice_begins;
    assert(room_ui_watch_menu("menu") == ESP_OK);
    lv_obj_t *menu_text = find_visible_text(lv_layer_top(), LV_SYMBOL_ENVELOPE "  Conversations");
    lv_obj_update_layout(menu_text);
    int standard_menu_height = lv_obj_get_height(menu_text);
    int standard_row_height = lv_obj_get_height(lv_obj_get_parent(menu_text));
    assert(room_ui_watch_menu("display") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LIST "  Reading text")));
    assert(visible_watch_text("Reading text") && visible_watch_text(LV_SYMBOL_OK "  Standard"));
    lv_obj_t *sample = find_visible_text(lv_layer_top(), "Hello from your assistant.");
    assert(lv_obj_get_style_text_font(sample, 0) == &lv_font_montserrat_14);
    fake_nvs_commit_error = 99;
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Larger")));
    assert(lv_obj_get_style_text_font(sample, 0) == &lv_font_montserrat_14);
    assert(visible_watch_text("Couldn't save. Try again."));
    fake_nvs_commit_error = 0;
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Larger")));
    assert(lv_obj_get_style_text_font(sample, 0) == &lv_font_montserrat_20);
    assert(visible_watch_text(LV_SYMBOL_OK "  Larger"));
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-reading-settings.ppm", path); write_frame(output); }
    room_agents_snapshot_t reading_roster = {.state = ROOM_AGENTS_READY, .revision = 950,
        .page = {.count = 1, .total = 1, .main_key = "main"}};
    strcpy(reading_roster.page.agents[0].id, "reading-agent");
    strcpy(reading_roster.page.agents[0].name, "Reading preview");
    assert(room_ui_watch_menu("agents") == ESP_OK);
    room_ui_store_agents(&reading_roster); room_ui_refresh();
    for (int density = OPENCLAW_DENSITY_COMPACT; density <= OPENCLAW_DENSITY_COMFORTABLE; ++density) {
        openclaw_density_set(density); room_ui_refresh();
        lv_obj_t *agent_name = find_visible_text(lv_layer_top(), "Reading preview");
        lv_obj_t *agent_id = find_visible_text(lv_layer_top(), "reading-agent");
        lv_obj_t *row = lv_obj_get_parent(agent_name);
        lv_obj_update_layout(row);
        if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-reading-agents-%d.ppm", path, density); write_frame(output); }
        assert(lv_obj_get_style_text_font(agent_name, 0) == &lv_font_montserrat_20);
        assert(lv_obj_get_style_text_font(agent_id, 0) == &lv_font_montserrat_20);
        lv_area_t name_area, id_area, row_area;
        lv_obj_get_coords(agent_name, &name_area);
        lv_obj_get_coords(agent_id, &id_area);
        lv_obj_get_coords(row, &row_area);
        assert(name_area.y1 >= row_area.y1 && name_area.y2 < id_area.y1 && id_area.y2 <= row_area.y2);
        assert(lv_obj_get_height(row) == (density == OPENCLAW_DENSITY_COMPACT ? 60 : 76));
    }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Reading preview")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LIST "  Conversations")));
    room_conversations_snapshot_t *chats = calloc(1, sizeof(*chats));
    assert(chats != NULL);
    chats->agent = reading_roster.page.agents[0];
    chats->revision = 951;
    chats->state = ROOM_AGENTS_READY;
    chats->page.count = ESP_OPENCLAW_DIRECTORY_PAGE_SIZE;
    for (size_t i = 0; i < chats->page.count; ++i) {
        snprintf(chats->page.sessions[i].title, sizeof(chats->page.sessions[i].title),
            "Conversation %zu: a longer title for the reading-size preview", i + 1);
        snprintf(chats->page.sessions[i].last_message, sizeof(chats->page.sessions[i].last_message),
            "%zu: A longer message preview for this conversation", i + 1);
    }
    room_ui_store_conversations(chats, conversation_generation);
    int standard_title_height = 0, standard_summary_height = 0;
    const int reading_sizes[] = {OPENCLAW_READING_STANDARD, OPENCLAW_READING_LARGE, OPENCLAW_READING_STANDARD};
    for (unsigned reading = 0; reading < sizeof(reading_sizes) / sizeof(reading_sizes[0]); ++reading) {
        openclaw_reading_set_size(reading_sizes[reading]);
        for (int density = OPENCLAW_DENSITY_COMPACT; density <= OPENCLAW_DENSITY_COMFORTABLE; ++density) {
            openclaw_density_set(density);
            for (int active = 0; active <= 1; ++active) {
                unsigned generation = conversation_generation;
                room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
                    .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = active ? ROOM_UI_TALK_ACTIVE : ROOM_UI_TALK_READY};
                room_ui_store_facts(&facts); room_ui_refresh();
                lv_obj_t *title = find_text_prefix(lv_layer_top(), "Conversation 1:");
                lv_obj_t *row = lv_obj_get_parent(title), *list = lv_obj_get_parent(row);
                lv_obj_scroll_to_y(list, 0, LV_ANIM_OFF); lv_obj_update_layout(list);
                if (path && reading < 2) {
                    char output[1024]; snprintf(output, sizeof(output), "%s-reading-chats-%u-%d-%d.ppm", path, reading, density, active);
                    write_frame(output);
                }
                for (size_t i = 0; i < chats->page.count; ++i) {
                    char title_prefix[32], summary_prefix[16];
                    snprintf(title_prefix, sizeof(title_prefix), "Conversation %zu:", i + 1);
                    snprintf(summary_prefix, sizeof(summary_prefix), "%zu:", i + 1);
                    lv_obj_t *name = find_text_prefix(list, title_prefix);
                    lv_obj_t *summary = find_text_prefix(list, summary_prefix);
                    assert(name && summary);
                    lv_area_t name_area, summary_area, row_area;
                    lv_obj_get_coords(name, &name_area); lv_obj_get_coords(summary, &summary_area);
                    lv_obj_get_coords(lv_obj_get_parent(name), &row_area);
                    assert(lv_obj_get_style_text_font(name, 0) == openclaw_reading_font());
                    assert(lv_obj_get_style_text_font(summary, 0) == openclaw_reading_font());
                    assert(name_area.y1 >= row_area.y1 && name_area.y2 < summary_area.y1 && summary_area.y2 <= row_area.y2);
                    assert(name_area.x1 >= row_area.x1 && name_area.x2 <= row_area.x2);
                    if (reading == 0) {
                        standard_title_height = lv_area_get_height(&name_area);
                        standard_summary_height = lv_area_get_height(&summary_area);
                    } else if (reading_sizes[reading] == OPENCLAW_READING_LARGE) {
                        assert(lv_area_get_height(&name_area) > standard_title_height);
                        assert(lv_area_get_height(&summary_area) > standard_summary_height);
                    } else {
                        assert(lv_area_get_height(&name_area) == standard_title_height);
                        assert(lv_area_get_height(&summary_area) == standard_summary_height);
                    }
                }
                char last_prefix[32]; snprintf(last_prefix, sizeof(last_prefix), "Conversation %zu:", chats->page.count);
                lv_obj_t *last = lv_obj_get_parent(find_text_prefix(list, last_prefix));
                lv_obj_scroll_to_view(last, LV_ANIM_OFF); lv_obj_update_layout(list);
                lv_area_t last_area, list_area;
                lv_obj_get_coords(last, &last_area); lv_obj_get_coords(list, &list_area);
                assert(lv_obj_get_scroll_y(list) > 0 && last_area.y1 >= list_area.y1 && last_area.y2 <= list_area.y2);
                assert(list_area.y2 < (active ? 370 : 432));
                assert(conversation_generation == generation && talk_starts == starts && voice_sends == sends);
                click_talk(last);
                assert(conversation_action == ROOM_CONVERSATIONS_READ && conversation_value == chats->page.count - 1);
                unsigned reader_generation = conversation_generation;
                chats->selected = chats->page.count - 1;
                chats->preview_state = ROOM_AGENTS_READY;
                ++chats->preview_revision;
                chats->preview.status = ESP_OPENCLAW_PREVIEW_OK;
                chats->preview.count = 1;
                strcpy(chats->preview.items[0].text, "Reader body stays below the selected title.");
                room_ui_store_conversations(chats, conversation_generation);
                lv_obj_t *reader_title = find_visible_fragment(lv_layer_top(), last_prefix);
                lv_obj_t *reader_body = find_visible_fragment(lv_layer_top(), "Reader body stays below");
                assert(reader_title && reader_body);
                if (path && reading < 2) {
                    char output[1024]; snprintf(output, sizeof(output), "%s-reading-reader-%u-%d-%d.ppm", path, reading, density, active);
                    write_frame(output);
                }
                assert(lv_obj_get_style_text_font(reader_title, 0) == openclaw_reading_font());
                assert(lv_obj_get_style_text_font(reader_body, 0) == openclaw_reading_font());
                assert(strcmp(lv_label_get_text(reader_title), chats->page.sessions[chats->selected].title) == 0);
                lv_area_t heading_area, body_area;
                lv_obj_get_coords(reader_title, &heading_area);
                lv_obj_get_coords(lv_obj_get_parent(reader_body), &body_area);
                assert(lv_area_get_height(&heading_area) == openclaw_reading_font()->line_height);
                assert(heading_area.y2 < body_area.y1 && body_area.y2 < (active ? 370 : 432));
                if (reading == 0 && density == OPENCLAW_DENSITY_COMPACT && !active) {
                    uint32_t initial = watch_label_pixels(reader_title);
                    bool moved = false;
                    for (unsigned sample = 0; sample < 30; ++sample) {
                        lv_tick_inc(200); lv_timer_handler();
                        if (watch_label_pixels(reader_title) != initial) moved = true;
                    }
                    assert(moved);
                    if (path) {
                        char output[1024]; snprintf(output, sizeof(output), "%s-reading-reader-scrolled.ppm", path);
                        write_frame(output);
                    }
                }
                assert(conversation_generation == reader_generation && talk_starts == starts && voice_sends == sends);
                click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Chats")));
                lv_obj_t *list_heading = find_visible_text(lv_layer_top(), "Conversations");
                assert(list_heading && lv_obj_get_style_text_font(list_heading, 0) == &lv_font_montserrat_20);
            }
        }
    }
    free(chats);
    room_ui_facts_t ready = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&ready);
    openclaw_reading_set_size(OPENCLAW_READING_LARGE);
    openclaw_density_set(OPENCLAW_DENSITY_COMPACT);
    assert(room_ui_watch_menu("menu") == ESP_OK);
    lv_obj_update_layout(menu_text);
    assert(lv_obj_get_height(menu_text) > standard_menu_height);
    assert(lv_obj_get_height(lv_obj_get_parent(menu_text)) == standard_row_height);
    lv_area_t text_area, row_area;
    lv_obj_get_coords(menu_text, &text_area);
    lv_obj_get_coords(lv_obj_get_parent(menu_text), &row_area);
    assert(text_area.y1 >= row_area.y1 && text_area.y2 <= row_area.y2);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-reading-menu-large.ppm", path); write_frame(output); }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_SETTINGS "  Settings")));
    lv_obj_t *display_text = find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Display");
    lv_obj_update_layout(display_text);
    assert(lv_obj_get_height(display_text) > standard_menu_height);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-reading-nav-settings-large.ppm", path); write_frame(output); }
    assert(room_ui_watch_menu("brightness") == ESP_OK);
    char percentage[16]; snprintf(percentage, sizeof(percentage), "%d%%", brightness);
    const lv_font_t *brightness_font = lv_obj_get_style_text_font(find_visible_text(lv_layer_top(), percentage), 0);
#if LV_FONT_MONTSERRAT_28
    bool brightness_restored = brightness_font == &lv_font_montserrat_28;
#else
    bool brightness_restored = brightness_font == &lv_font_montserrat_14;
#endif
    assert(room_ui_watch_menu("device") == ESP_OK);
    assert(room_ui_watch_menu("display") == ESP_OK);
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(room_ui_watch_menu("reading") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Display")));
    bool direct_parent_restored = visible_watch_text(LV_SYMBOL_LEFT " Settings");
    if (!brightness_restored) fputs("Reading leaked its font into Brightness\n", stderr);
    if (!direct_parent_restored) fputs("Direct reading entry reused the old This Watch parent\n", stderr);
    assert(brightness_restored && direct_parent_restored);
    assert(room_ui_watch_menu("home") == ESP_OK);
    room_voice_snapshot_t draft = {.state = ROOM_VOICE_DRAFT, .generation = 900,
        .recipient_revision = 42, .owner_incarnation = 7, .recipient = "Kitsune",
        .text = "A longer draft should stay readable. Its words wrap inside the existing reading area, and the rest remains available by scrolling. A larger font must never submit this message or start the microphone."};
    room_ui_store_voice(&draft); room_ui_refresh();
    lv_obj_t *text = find_visible_text(lv_layer_top(), draft.text);
    assert(text != NULL && lv_obj_get_style_text_font(text, 0) == &lv_font_montserrat_20);
    lv_obj_update_layout(text);
    int larger_height = lv_obj_get_height(text);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-reading-large.ppm", path); write_frame(output); }
    assert(room_ui_watch_menu("reading") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Standard")));
    assert(room_ui_watch_menu("agents") == ESP_OK);
    room_ui_store_agents(&reading_roster); room_ui_refresh();
    lv_obj_t *standard_agent = find_visible_text(lv_layer_top(), "Reading preview");
    assert(standard_agent && lv_obj_get_style_text_font(standard_agent, 0) == &lv_font_montserrat_14);
    assert(room_ui_watch_menu("home") == ESP_OK);
    ++draft.generation; room_ui_store_voice(&draft); room_ui_refresh();
    text = find_visible_text(lv_layer_top(), draft.text);
    lv_obj_update_layout(text);
    assert(lv_obj_get_style_text_font(text, 0) == &lv_font_montserrat_14 && lv_obj_get_height(text) < larger_height);
    assert(talk_starts == starts && voice_sends == sends && voice_begins == begins);
    draft.state = ROOM_VOICE_READY; room_ui_store_voice(&draft); room_ui_refresh();
    assert(room_ui_watch_menu("menu") == ESP_OK);
    lv_obj_update_layout(menu_text);
    assert(lv_obj_get_height(menu_text) == standard_menu_height);
    assert(room_ui_watch_menu("home") == ESP_OK);
    puts("watch reading size: native preview, draft reflow and no send/capture side effects passed");
}

static void check_watch_density(const char *path)
{
    unsigned starts = talk_starts, sends = voice_sends;
    assert(room_ui_watch_menu("display") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LIST "  List spacing")));
    assert(visible_watch_text(LV_SYMBOL_OK "  Compact"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Comfortable")));
    assert(visible_watch_text(LV_SYMBOL_OK "  Comfortable"));
    assert(room_ui_watch_menu("menu") == ESP_OK);
    lv_obj_t *agents = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LIST "  Agents"));
    lv_obj_t *menu = lv_obj_get_parent(agents);
    lv_obj_t *settings = lv_obj_get_parent(find_text(menu, LV_SYMBOL_SETTINGS "  Settings"));
    lv_obj_update_layout(menu);
    assert(lv_obj_get_height(agents) == 60);
    assert(lv_obj_get_style_text_font(lv_obj_get_child(agents, 0), 0) == &lv_font_montserrat_14);
    lv_obj_scroll_to_y(menu, 0, LV_ANIM_OFF);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-density-comfortable.ppm", path); write_frame(output); }
    lv_obj_scroll_to_view(settings, LV_ANIM_OFF);
    lv_obj_update_layout(menu);
    assert(lv_obj_get_scroll_y(menu) > 0);
    click_talk(settings);
    assert(visible_watch_text("Settings"));
    lv_obj_t *messaging = lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_ENVELOPE "  Messaging"));
    lv_obj_scroll_to_view(messaging, LV_ANIM_OFF);
    lv_obj_update_layout(messaging);
    click_talk(messaging);
    assert(visible_watch_text("Messaging"));
    room_agents_snapshot_t roster = {.state = ROOM_AGENTS_READY, .revision = 901,
        .page = {.count = 3, .total = 3}};
    for (unsigned i = 0; i < 3; ++i) {
        snprintf(roster.page.agents[i].id, sizeof(roster.page.agents[i].id), "density-%u", i);
        snprintf(roster.page.agents[i].name, sizeof(roster.page.agents[i].name), "Assistant %u", i + 1);
    }
    unsigned selections = agent_selections;
    assert(room_ui_watch_menu("agents") == ESP_OK);
    room_ui_store_agents(&roster); room_ui_refresh();
    lv_obj_t *first_agent = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Assistant 1"));
    lv_obj_t *last_agent = lv_obj_get_parent(find_text(lv_obj_get_parent(first_agent), "Assistant 3"));
    lv_obj_update_layout(first_agent);
    assert(lv_obj_get_height(first_agent) == 76);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-density-agents.ppm", path); write_frame(output); }
    lv_obj_scroll_to_view(last_agent, LV_ANIM_OFF);
    lv_obj_update_layout(last_agent);
    click_talk(last_agent);
    assert(visible_watch_text("Use for next Talk") && agent_selections == selections);
    assert(room_ui_watch_menu("density") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Compact")));
    assert(openclaw_density() == OPENCLAW_DENSITY_COMPACT);
    assert(room_ui_watch_menu("menu") == ESP_OK);
    lv_obj_update_layout(menu);
    assert(lv_obj_get_scroll_y(menu) == 0);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-density-menu-return.ppm", path); write_frame(output); }
    agents = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LIST "  Agents"));
    lv_obj_update_layout(agents);
    assert(lv_obj_get_height(agents) == 44);
    assert(talk_starts == starts && voice_sends == sends);
    puts("watch list spacing: touch choices, scroll reachability, fixed typography and no Talk/send passed");
}

static void check_watch_help(const char *path)
{
    unsigned starts = talk_starts, stops = talk_stops, sends = voice_sends, begins = voice_begins;
    unsigned selections = agent_selections;
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    assert(room_ui_watch_menu("help") == ESP_OK);
    assert(visible_watch_text("Help"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Settings")));
    lv_obj_t *entry = lv_obj_get_parent(find_text(lv_layer_top(), "?  Help"));
    lv_obj_scroll_to_view(entry, LV_ANIM_OFF);
    lv_obj_update_layout(entry);
    click_talk(entry);
    assert(visible_watch_text("Help") && watch_status_pixels(284, 307) > 0);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-help.ppm", path); write_frame(output); }
    const char *topics[] = {LV_SYMBOL_HOME "  Navigation", LV_SYMBOL_ENVELOPE "  Messages",
        LV_SYMBOL_USB "  USB setup", LV_SYMBOL_WIFI "  Status"};
    const char *content[] = {"Tap Menu", "Hold to record", "gateway setup-code", "Wi-Fi and Gateway"};
    for (unsigned i = 0; i < 4; ++i) {
        lv_obj_t *topic = lv_obj_get_parent(find_visible_text(lv_layer_top(), topics[i]));
        lv_obj_scroll_to_view(topic, LV_ANIM_OFF);
        click_talk(topic);
        lv_obj_t *body = find_visible_fragment(lv_layer_top(), content[i]);
        assert(body != NULL && lv_obj_get_style_text_font(body, 0) == &lv_font_montserrat_14);
        lv_area_t bounds;
        lv_obj_get_coords(lv_obj_get_parent(body), &bounds);
        assert(bounds.x1 >= 26 && bounds.x2 < 342 && bounds.y1 >= 120 && bounds.y2 < 432);
        if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-help-%u.ppm", path, i); write_frame(output); }
        click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Help")));
        assert(visible_watch_text("Help"));
    }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Settings")));
    assert(visible_watch_text("Settings"));
    assert(room_ui_watch_menu("device") == ESP_OK);
    entry = lv_obj_get_parent(find_text(lv_layer_top(), "?  Help"));
    lv_obj_scroll_to_view(entry, LV_ANIM_OFF); click_talk(entry);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " This Watch")));
    assert(visible_watch_text("This Watch"));
    touch_talk(entry, true);
    assert(room_ui_watch_menu("home") == ESP_OK);
    touch_talk(entry, false);
    assert(lv_obj_is_visible(watch_menu_button) && !visible_watch_text("Help"));

    facts = (room_ui_facts_t){.wifi = ROOM_UI_WIFI_UNCONFIGURED,
        .gateway = ROOM_UI_GATEWAY_NO_SESSION, .talk = ROOM_UI_TALK_NO_SESSION};
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_SETUP, NULL);
    assert(room_ui_watch_menu("help") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_USB "  USB setup")));
    assert(find_visible_fragment(lv_layer_top(), "gateway setup-code") != NULL);
    assert(watch_status_pixels(284, 307) == 0);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-help-offline.ppm", path); write_frame(output); }
    facts = (room_ui_facts_t){.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts); room_ui_set(ROOM_UI_IDLE, NULL);

    assert(room_ui_watch_menu("reading") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Larger")));
    assert(room_ui_watch_menu("density") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Comfortable")));
    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts);
    assert(room_ui_watch_menu("help") == ESP_OK);
    lv_obj_t *status = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_WIFI "  Status"));
    lv_obj_scroll_to_view(status, LV_ANIM_OFF); lv_obj_update_layout(status);
    assert(lv_obj_get_height(status) == 60 && lv_obj_get_scroll_y(lv_obj_get_parent(status)) > 0);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-help-comfortable-call.ppm", path); write_frame(output); }
    click_talk(status);
    assert(find_visible_fragment(lv_layer_top(), "Wi-Fi and Gateway") != NULL);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Help")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_ENVELOPE "  Messages")));
    lv_obj_t *body = find_visible_fragment(lv_layer_top(), "Hold to record");
    lv_obj_t *viewport = lv_obj_get_parent(body);
    lv_obj_update_layout(viewport);
    assert(lv_obj_get_style_text_font(body, 0) == &lv_font_montserrat_20);
    assert(lv_obj_get_scroll_bottom(viewport) > 0);
    lv_area_t bounds; lv_obj_get_coords(viewport, &bounds);
    assert(bounds.y2 < 370 && visible_watch_text("Return to call"));
    lv_obj_scroll_to_y(viewport, lv_obj_get_scroll_bottom(viewport), LV_ANIM_OFF);
    int32_t scroll = lv_obj_get_scroll_y(viewport);
    status_tick(); room_ui_refresh();
    assert(scroll > 0 && lv_obj_get_scroll_y(viewport) == scroll);
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-help-large-call.ppm", path); write_frame(output); }
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(room_ui_watch_menu("help") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_ENVELOPE "  Messages")));
    assert(lv_obj_get_scroll_y(viewport) == 0);
    assert(room_ui_watch_menu("reading") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Standard")));
    assert(room_ui_watch_menu("density") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Compact")));
    facts.talk = ROOM_UI_TALK_READY; room_ui_store_facts(&facts);
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(talk_starts == starts && talk_stops == stops && voice_sends == sends && voice_begins == begins);
    assert(agent_selections == selections);
    puts("watch Help: touch entry, topics, Back, larger reading, retained scrolling and call safety passed");
}

static void check_live_talk(const char *path)
{
    if (width == 1280) {
        assert(room_ui_watch_menu("display") == ESP_OK);
        lv_obj_t *toggle = lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_LIST "  Show transcript: On"));
        assert(toggle);
        lv_obj_scroll_to_view(toggle, LV_ANIM_OFF);
        fake_nvs_commit_error = 99;
        click_talk(toggle);
        assert(find_visible_fragment(lv_layer_top(), "Show transcript: Off (not saved)"));
        assert(!room_live_talk_shows_transcript());
        fake_nvs_commit_error = 0;
        lv_obj_t *retry = lv_obj_get_parent(find_text(lv_layer_top(), "Retry save"));
        assert(retry);
        lv_obj_scroll_to_view(retry, LV_ANIM_OFF);
        click_talk(retry);
        assert(!find_visible_text(lv_layer_top(), "Retry save"));
        assert(!room_live_talk_shows_transcript());
        if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-transcript-menu.ppm", path); write_frame(output); }
        assert(openclaw_preferences_load(OPENCLAW_PREFERENCE_TRANSCRIPT, 1) == 0);
        lv_obj_scroll_to_view(toggle, LV_ANIM_OFF);
        assert(visible_watch_text(LV_SYMBOL_LIST "  Show transcript: Off"));
        click_talk(toggle);
        assert(room_live_talk_shows_transcript());
        assert(room_ui_watch_menu("home") == ESP_OK);
    }
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_ACTIVE};
    room_ui_store_facts(&facts);
    assert(room_ui_watch_menu("call") == ESP_OK);
    esp_openclaw_talk_snapshot_t view = {.sequence = 2, .phase = ESP_OPENCLAW_TALK_LISTENING,
        .turn_active = true, .user_text = "Tell me about the project"};
    strcpy(view.turn_id, "turn-1");
    room_ui_store_live_talk(&view);
    room_ui_set(ROOM_UI_LISTENING, NULL);
    assert(find_visible_text(lv_layer_top(), "Listening"));
    assert(find_visible_fragment(lv_layer_top(), "You (partial)"));
    if (width == 1280) {
        lv_obj_t *end = find_visible_text(lv_layer_top(), "End call");
        assert(end != NULL);
#if LV_FONT_MONTSERRAT_28
        assert(lv_obj_get_style_text_font(end, 0) == &lv_font_montserrat_28);
#else
        assert(lv_obj_get_style_text_font(end, 0) == &lv_font_montserrat_14);
#endif
        if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-transcript-on.ppm", path); write_frame(output); }
        room_live_talk_set_transcript(false);
        room_ui_refresh();
        assert(!find_visible_fragment(lv_layer_top(), "You (partial)"));
        if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-transcript-off.ppm", path); write_frame(output); }
        assert(find_visible_text(lv_layer_top(), "Listening"));
        assert(find_visible_text(lv_layer_top(), "End call"));
        room_live_talk_set_transcript(true);
        room_ui_refresh();
        assert(find_visible_fragment(lv_layer_top(), "You (partial)"));
        openclaw_reading_set_size(OPENCLAW_READING_LARGE);
        room_ui_refresh();
        assert(lv_obj_get_style_text_font(find_visible_text(lv_layer_top(), "Listening"), 0) == room_tab5_font_36());
        openclaw_reading_set_size(OPENCLAW_READING_STANDARD);
        room_ui_refresh();
    }
    view.user_final = true;
    view.agent_incomplete = true;
    view.phase = ESP_OPENCLAW_TALK_SPEAKING;
    strcpy(view.agent_text, "The project is ready for review.");
    ++view.sequence;
    room_ui_store_live_talk(&view);
    room_ui_set(ROOM_UI_SPEAKING, NULL);
    assert(find_visible_text(lv_layer_top(), "Agent speaking"));
    assert(find_visible_fragment(lv_layer_top(), "Agent (partial)"));
    assert(find_visible_fragment(lv_layer_top(), "[Incomplete text]"));
    if (path) { char output[1024]; snprintf(output, sizeof(output), "%s-live-talk.ppm", path); write_frame(output); }
    view.agent_final = true;
    view.agent_incomplete = false;
    ++view.sequence;
    room_ui_store_live_talk(&view);
    room_ui_refresh();
    assert(!find_visible_fragment(lv_layer_top(), "Agent (partial)"));
    assert(!find_visible_fragment(lv_layer_top(), "[Incomplete text]"));
    assert(room_ui_watch_menu("menu") == ESP_OK);
    assert(!find_visible_text(lv_layer_top(), "Agent speaking"));
    assert(room_ui_watch_menu("call") == ESP_OK);
    assert(find_visible_text(lv_layer_top(), "Agent speaking"));
    room_ui_store_live_talk(NULL);
    facts.talk = ROOM_UI_TALK_READY;
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(!find_visible_fragment(lv_layer_top(), "The project is ready for review."));
}

static void check_tab5_device_navigation(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_ACTIVE};
    room_ui_store_facts(&facts);
    unsigned starts = talk_starts, stops = talk_stops;
    assert(room_ui_watch_menu("menu") == ESP_OK);
    lv_obj_t *menu_row = lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_CHARGE "  Devices"));
    lv_obj_scroll_to_view(menu_row, LV_ANIM_OFF);
    click_talk(menu_row);
    assert(device_open && visible_watch_text("Devices"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_HOME "  This Tab5")));
    assert(!device_open && visible_watch_text("This Tab5"));
    if (path) {
        char output[1024];
        snprintf(output, sizeof(output), "%s-local-device.ppm", path);
        write_frame(output);
    }
    const char *pages[] = {LV_SYMBOL_WIFI "  Connection", LV_SYMBOL_IMAGE "  Display"};
    for (unsigned i = 0; i < 2; ++i) {
        click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), pages[i])));
        click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " This Tab5")));
        assert(visible_watch_text("This Tab5"));
    }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Devices")));
    assert(device_open);
    esp_openclaw_devices_snapshot_t view = {.state = ESP_OPENCLAW_DEVICES_READY, .revision = 1, .count = 1};
    strcpy(view.devices[0].id, "desk-node");
    strcpy(view.devices[0].name, "Desk node");
    for (unsigned large = 0; large < 2; ++large) {
        openclaw_reading_set_size(large ? OPENCLAW_READING_LARGE : OPENCLAW_READING_STANDARD);
        openclaw_density_set(large ? OPENCLAW_DENSITY_COMFORTABLE : OPENCLAW_DENSITY_COMPACT);
        ++view.revision;
        room_ui_store_devices(&view, device_generation);
        room_ui_refresh();
        lv_obj_t *row = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Desk node"));
        lv_area_t row_area, list_area;
        lv_obj_get_coords(row, &row_area);
        lv_obj_get_coords(lv_obj_get_parent(row), &list_area);
        int visible_bottom = row_area.y2 < list_area.y2 ? row_area.y2 : list_area.y2;
        assert(row_area.x1 >= 160 && row_area.x2 < 1120 && row_area.y1 >= 320);
        assert(visible_bottom - row_area.y1 + 1 >= 96 && row_area.y2 <= list_area.y2 && list_area.y2 < 440);
        if (path && large) {
            char output[1024];
            snprintf(output, sizeof(output), "%s-devices-active-large.ppm", path);
            write_frame(output);
        }
    }
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Return to call")));
    assert(!device_open && visible_watch_text("End call"));
    assert(talk_starts == starts && talk_stops == stops);
    openclaw_reading_set_size(OPENCLAW_READING_STANDARD);
    openclaw_density_set(OPENCLAW_DENSITY_COMPACT);
}

static void check_tab5_shell(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    lv_obj_t *talk = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Talk to agent"));
    lv_obj_update_layout(lv_layer_top());
    lv_area_t area;
    lv_obj_get_coords(talk, &area);
    assert(lv_obj_get_height(talk) >= 104 && area.x1 >= 0 && area.x2 < width && area.y2 < height);
    snapshot(path);
    click_talk(talk);
    assert(talk_starts == 1);
    room_ui_talk_target_t target = {.revision = 2, .selected = true, .name = "Kitsune"};
    room_ui_store_talk_target(&target);
    touch_talk(talk, true);
    ++target.revision;
    deny_display = true;
    room_ui_store_talk_target(&target);
    touch_talk(talk, false);
    deny_display = false;
    room_ui_refresh();
    assert(talk_starts == 1); // A stale rendered recipient cannot start a call.
    lv_obj_t *menu = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_BARS " Menu"));
    click_talk(menu);
    lv_obj_t *connection = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_WIFI "  Connection"));
    lv_obj_update_layout(lv_layer_top());
    assert(lv_obj_get_height(connection) >= 96);
    click_talk(connection);
    assert(find_visible_text(lv_layer_top(), "Connection"));
    assert(!lv_obj_is_visible(talk));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Menu")));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LEFT " Home")));
    assert(lv_obj_is_visible(talk));
    facts.talk = ROOM_UI_TALK_ACTIVE;
    room_ui_store_facts(&facts);
    room_ui_refresh();
    assert(find_visible_text(lv_layer_top(), "End call"));
    lv_refr_now(display);
    size_t frame_bytes = (size_t)width * height * 4;
    uint8_t *active_frame = malloc(frame_bytes);
    assert(active_frame != NULL);
    memcpy(active_frame, frame, frame_bytes);
    target.avatar.kind = ESP_OPENCLAW_AVATAR_FOX;
    snprintf(target.name, sizeof(target.name), "Future recipient");
    ++target.revision;
    room_ui_store_talk_target(&target);
    room_ui_refresh();
    lv_refr_now(display);
    assert(memcmp(active_frame, frame, frame_bytes) == 0);
    free(active_frame);
    click_talk(menu);
    assert(find_visible_text(lv_layer_top(), "Return to call"));
    click_talk(talk);
    assert(find_visible_text(lv_layer_top(), "End call") && talk_stops == 0);
    click_talk(talk);
    assert(talk_stops == 1);
    room_diagnostics_open();
    assert(!lv_obj_is_visible(talk));
    room_diagnostics_close();
    canvas_active = true;
    room_ui_refresh();
    assert(!lv_obj_is_visible(talk));
    canvas_active = false;
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(display_depth == 0 && critical_depth == 0);
}

static void check_tab5_agents(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("agents") == ESP_OK && agent_open);
    room_agents_snapshot_t roster = {.state = ROOM_AGENTS_READY, .revision = 40,
        .page = {.count = 4, .total = 4, .main_key = "main"}};
    for (unsigned i = 0; i < 4; ++i) {
        snprintf(roster.page.agents[i].id, sizeof(roster.page.agents[i].id), "agent-%u", i);
        snprintf(roster.page.agents[i].name, sizeof(roster.page.agents[i].name), "Assistant %u", i);
    }
    strcpy(roster.page.agents[0].name, "Kitsune");
    strcpy(roster.page.agents[0].emoji, "🦊");
    room_ui_store_agents(&roster);
    lv_obj_t *row = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Kitsune"));
    lv_obj_update_layout(lv_layer_top());
    assert(lv_obj_get_height(row) >= 96 && lv_obj_get_width(row) >= 900);
    char output[1024];
    if (path) { snprintf(output, sizeof(output), "%s-agents.ppm", path); write_frame(output); }
    touch_talk(row, true);
    ++roster.revision;
    room_ui_store_agents(&roster);
    touch_talk(row, false);
    assert(!find_visible_text(lv_layer_top(), "Use for next Talk"));
    click_talk(row);
    lv_obj_t *choose = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Use for next Talk"));
    lv_obj_t *chats = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_LIST "  Conversations"));
    lv_obj_update_layout(lv_layer_top());
    assert(lv_obj_get_height(choose) >= 96 && lv_obj_get_height(chats) >= 96);
    if (path) { snprintf(output, sizeof(output), "%s-agent.ppm", path); write_frame(output); }
    unsigned selections = agent_selections;
    click_talk(choose);
    assert(agent_selections == selections + 1 && selected_revision == roster.revision);
    room_ui_talk_target_t target = {.selected = true, .revision = 10, .id = "agent-0", .name = "Kitsune",
        .avatar = {.kind = ESP_OPENCLAW_AVATAR_FOX}};
    room_ui_store_talk_target(&target);
    room_ui_agent_selection_complete(ESP_OK);
    click_talk(chats);
    assert(room_ui_wants_conversations() && conversation_action == ROOM_CONVERSATIONS_OPEN);
    room_conversations_snapshot_t *view = calloc(1, sizeof(*view));
    assert(view);
    view->agent = roster.page.agents[0];
    view->revision = 1;
    view->state = ROOM_AGENTS_READY;
    view->page.count = 1;
    strcpy(view->page.sessions[0].title, "Project notes");
    strcpy(view->page.sessions[0].last_message, latin_text);
    room_ui_store_conversations(view, conversation_generation);
    lv_obj_t *thread = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Project notes"));
    lv_obj_update_layout(lv_layer_top());
    assert(lv_obj_get_height(thread) >= 96);
    if (path) { snprintf(output, sizeof(output), "%s-chats.ppm", path); write_frame(output); }
    click_talk(thread);
    assert(conversation_action == ROOM_CONVERSATIONS_READ && conversation_value == 0);
    view->selected = 0;
    view->preview_revision = 1;
    view->preview_state = ROOM_AGENTS_READY;
    view->preview.status = ESP_OPENCLAW_PREVIEW_OK;
    view->preview.count = 1;
    view->preview.items[0].role = ESP_OPENCLAW_PREVIEW_USER;
    strcpy(view->preview.items[0].text, latin_text);
    room_ui_store_conversations(view, conversation_generation);
    assert(find_visible_fragment(lv_layer_top(), latin_text));
    if (path) { snprintf(output, sizeof(output), "%s-reader.ppm", path); write_frame(output); }
#if LV_FONT_MONTSERRAT_28 && LV_FONT_MONTSERRAT_36
    check_tab5_latin(lv_layer_top(), path, "latin-reader");
#endif
    check_reader_composer(path);
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(!find_visible_fragment(lv_layer_top(), latin_text));
    free(view);
}

static void settings_snapshot(const char *base, const char *state)
{
    if (base == NULL) return;
    char path[1024];
    snprintf(path, sizeof(path), "%s-settings-%s.ppm", base, state);
    write_frame(path);
}

static void check_tab5_settings(const char *path)
{
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    unsigned before = toggles;
    touch_point = (lv_point_t){16, 680};
    touch_state = LV_INDEV_STATE_PRESSED;
    lv_indev_read(touchscreen);
    touch_state = LV_INDEV_STATE_RELEASED;
    lv_indev_read(touchscreen);
    assert(toggles == before && !canvas_active); // Blank Home touches cannot summon Canvas.

    assert(room_ui_watch_menu("menu") == ESP_OK);
    lv_obj_t *settings = lv_obj_get_parent(find_text(lv_layer_top(), LV_SYMBOL_SETTINGS "  Settings"));
    lv_obj_scroll_to_view(settings, LV_ANIM_OFF);
    click_talk(settings);
    assert(visible_watch_text("Settings"));
    assert(visible_watch_text(LV_SYMBOL_WIFI " Wi-Fi    /    Connected"));
    lv_obj_t *display_row = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Display"));
    assert(lv_obj_get_height(display_row) >= 96);
    settings_snapshot(path, "menu");
    click_talk(display_row);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_IMAGE "  Brightness")));
    lv_obj_t *dimmer = lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_MINUS "  5%"));
    assert(lv_obj_get_height(dimmer) >= 96);
    click_talk(dimmer);
    assert(brightness == 75 && visible_watch_text("75%"));
    fail_brightness = true;
    assert(room_ui_watch_brightness(50) == ESP_ERR_TIMEOUT && brightness == 75);
    assert(visible_watch_text("Couldn't change. Try again."));
    fail_brightness = false;
    assert(room_ui_watch_brightness(10) == ESP_OK);
    assert(room_ui_camera_indicator_begin() == ESP_OK && brightness == 40);
    assert(room_ui_apply_display_brightness(0) == ESP_OK && brightness == 40);
    room_ui_camera_indicator_end();
    assert(brightness == 10);
    assert(room_ui_watch_brightness(80) == ESP_OK);
    settings_snapshot(path, "brightness");

    assert(room_ui_watch_menu("reading") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Larger")));
    assert(openclaw_reading_size() == OPENCLAW_READING_LARGE);
    assert(lv_obj_get_style_text_font(find_visible_text(lv_layer_top(), "Hello from your assistant."), 0)->line_height >= 36);
    settings_snapshot(path, "large");
    openclaw_reading_set_size(OPENCLAW_READING_STANDARD);

    room_ui_set_messaging_handler(request_messaging);
    room_messaging_snapshot_t access = {.state = ROOM_MESSAGING_REQUIRED,
        .revision = 701, .connected = true, .can_request = true};
    room_ui_store_messaging(&access);
    assert(room_ui_watch_menu("messaging") == ESP_OK);
    lv_obj_t *request = lv_obj_get_parent(find_visible_text(lv_layer_top(), "Request access"));
    assert(lv_obj_get_height(request) >= 96);
    unsigned requests = messaging_requests;
    touch_talk(request, true);
    ++access.revision;
    room_ui_store_messaging(&access);
    touch_talk(request, false);
    assert(messaging_requests == requests);
    click_talk(request);
    assert(messaging_requests == requests + 1 && messaging_revision == access.revision);
    access.state = ROOM_MESSAGING_WAITING;
    access.can_request = false;
    ++access.revision;
    room_ui_store_messaging(&access);
    assert(visible_watch_text("Awaiting approval"));
    settings_snapshot(path, "approval");
    access.state = ROOM_MESSAGING_ERROR;
    ++access.revision;
    room_ui_store_messaging(&access);
    settings_snapshot(path, "error");

    assert(room_ui_watch_menu("help") == ESP_OK);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), LV_SYMBOL_USB "  USB setup")));
    assert(find_visible_fragment(lv_layer_top(), "QR and Bluetooth phone pairing are not available."));
    settings_snapshot(path, "setup");
    facts.wifi = ROOM_UI_WIFI_OFFLINE;
    facts.gateway = ROOM_UI_GATEWAY_NO_SESSION;
    facts.talk = ROOM_UI_TALK_NO_SESSION;
    room_ui_store_facts(&facts);
    wifi_status = (esp_openclaw_node_wifi_status_t){.has_saved_network = true,
        .ssid = "Studio Wi-Fi", .last_disconnect_reason = 201};
    assert(room_ui_watch_menu("connection") == ESP_OK);
    assert(find_visible_fragment(lv_layer_top(), "Disconnect code: 201"));
    settings_snapshot(path, "offline");
    unsigned reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads + 1);
    assert(room_ui_apply_display_brightness(0) == ESP_OK);
    reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads);
    assert(room_ui_apply_display_brightness(80) == ESP_OK);
    status_tick();
    assert(wifi_reads == reads + 1);
    assert(room_ui_watch_menu("home") == ESP_OK);
    reads = wifi_reads;
    status_tick();
    assert(wifi_reads == reads);
    assert(display_depth == 0 && critical_depth == 0);
    puts("tab5 settings: native controls, brightness failures and camera floor, stale approval, USB help, offline facts passed");
}

static void open_phone_setup(void)
{
    setup_snapshot = (esp_openclaw_setup_runtime_snapshot_t){.can_open = true};
    assert(room_ui_watch_menu("settings") == ESP_OK);
    lv_obj_t *entry = find_text(lv_layer_top(), LV_SYMBOL_BLUETOOTH "  Phone setup");
    assert(entry);
    lv_obj_scroll_to_view(lv_obj_get_parent(entry), LV_ANIM_OFF);
    assert(lv_obj_is_visible(entry));
    click_talk(lv_obj_get_parent(entry));
    assert(visible_watch_text("Phone setup") && visible_watch_text("Start phone setup"));
    assert(!room_face_is_visible());
}

static void canvas_load_started(lv_event_t *event)
{
    unsigned *before = lv_event_get_user_data(event);
    assert(setup_cancels == *before + 1 && cancelled_request == setup_request);
    assert(lv_indev_get_read_cb(touchscreen) == read_touch);
}

static void check_watch_phone_setup(void)
{
    assert(room_board_display_lock(100)); /* The LVGL task and board sample hold this recursive lock. */
    room_ui_set_setup_runtime((esp_openclaw_setup_runtime_handle_t)&setup_snapshot);
    room_ui_facts_t facts = {.wifi = ROOM_UI_WIFI_CONNECTED,
        .gateway = ROOM_UI_GATEWAY_CONNECTED, .talk = ROOM_UI_TALK_READY};
    room_ui_store_facts(&facts);
    room_ui_set(ROOM_UI_IDLE, NULL);
    assert(room_ui_watch_menu("phone-setup") == ESP_ERR_INVALID_ARG); /* local entry only */
    open_phone_setup();
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Start phone setup")));
    assert(setup_opens == 1 && setup_request == 1);
    room_ui_boot_sample(false); /* Old request-0 snapshot cannot lose the new cancel ID. */
    assert(room_ui_watch_menu("home") == ESP_OK);
    assert(setup_cancels == 1 && cancelled_request == 1);

    open_phone_setup();
    setup_result = ESP_ERR_TIMEOUT;
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Start phone setup")));
    assert(visible_watch_text("Action unavailable. Tap Retry or Cancel."));
    room_ui_boot_sample(false);
    assert(setup_opens == 2); /* Polling cannot replay a rejected open. */
    setup_result = ESP_OK;
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Retry")));
    assert(setup_opens == 3);
    setup_snapshot = (esp_openclaw_setup_runtime_snapshot_t){.request_id = setup_request, .peer = 22,
        .phase = ESP_OPENCLAW_SETUP_RUNTIME_ACTIVE,
        .session = {.generation = 33, .phase = ESP_OPENCLAW_SETUP_COMPARISON}, .comparison = "ABCD 1234"};
    assert(room_ui_boot_sample(false));
    lv_refr_now(display);
    touch_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Codes match")), false);
    assert(setup_actions == 0); /* BOOT release sampled before paint is insufficient. */
    assert(room_ui_boot_sample(false));
    assert(setup_actions == 1 && setup_action == ESP_OPENCLAW_SETUP_LOCAL_NEUTRAL);
    assert(action_request == setup_request && action_generation == 33 && action_peer == 22);
    if (getenv("SETUP_WATCH_FRAME")) write_frame(getenv("SETUP_WATCH_FRAME"));
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Codes match")));
    assert(setup_actions == 2 && setup_action == ESP_OPENCLAW_SETUP_LOCAL_CONFIRM);
    unsigned cancelled = setup_cancels;
    assert(room_ui_boot_sample(true)); /* BOOT cancels; it cannot confirm or toggle Canvas. */
    assert(setup_cancels == cancelled + 1 && visible_watch_text("Settings"));
    assert(!room_ui_boot_sample(false));
    assert(setup_actions == 2);

    open_phone_setup();
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Start phone setup")));
    setup_snapshot = (esp_openclaw_setup_runtime_snapshot_t){.request_id = setup_request,
        .phase = ESP_OPENCLAW_SETUP_RUNTIME_ERROR, .error = ESP_ERR_TIMEOUT,
        .session = {.generation = 33}};
    room_ui_boot_sample(false);
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Retry")));
    assert(setup_actions == 3 && setup_action == ESP_OPENCLAW_SETUP_LOCAL_RETRY);
    assert(action_request == setup_request && action_generation == 33 && action_peer == 0);
    cancelled = setup_cancels;
    assert(room_ui_apply_display_brightness(0) == ESP_OK);
    assert(setup_cancels == cancelled + 1 && brightness == 0);
    assert(!visible_watch_text("Phone setup") && lv_indev_get_read_cb(touchscreen) == read_touch);
    assert(room_ui_apply_display_brightness(80) == ESP_OK);
    assert(visible_watch_text("Settings") && !visible_watch_text("Phone setup"));
    open_phone_setup();
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Start phone setup")));
    cancelled = setup_cancels;
    assert(room_ui_camera_indicator_begin() == ESP_OK);
    assert(setup_cancels == cancelled + 1 && !visible_watch_text("Phone setup"));
    room_ui_camera_indicator_end();
    open_phone_setup();
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Start phone setup")));
    cancelled = setup_cancels;
    room_diagnostics_open();
    assert(setup_cancels == cancelled + 1);
    room_diagnostics_close();

    open_phone_setup();
    click_talk(lv_obj_get_parent(find_visible_text(lv_layer_top(), "Start phone setup")));
    cancelled = setup_cancels;
    lv_obj_t *status = lv_screen_active();
    room_canvas_screen = lv_obj_create(NULL);
    lv_obj_add_event_cb(room_canvas_screen, canvas_load_started, LV_EVENT_SCREEN_LOAD_START, &cancelled);
    assert(room_board_display_lock(100));
    room_canvas_activate_locked(); /* Actual production takeover, not the fixture Canvas adapter. */
    assert(lv_screen_active() == room_canvas_screen && setup_cancels == cancelled + 1);
    lv_screen_load(status);
    lv_obj_delete(room_canvas_screen);
    room_canvas_screen = NULL;
    room_canvas_active = false;
    room_board_display_unlock();
    room_ui_refresh();
    room_board_display_unlock();
    puts("Watch phone setup: local entry, exact runtime IDs, explicit retry, fresh BOOT, power/overlay/real Canvas revocation passed");
}

int main(int argc, char **argv)
{
    assert(argc >= 2);
    bool watch = strcmp(argv[1], "watch") == 0;
    bool tab5 = strcmp(argv[1], "tab5") == 0;
    bool animated = watch || strcmp(argv[1], "animated") == 0;
    int idle = strcmp(argv[1], "tab5") == 0 ? 18 : 0;
    width = watch ? 368 : animated ? 410 : 1280;
    height = watch ? 448 : animated ? 502 : 720;
    lv_init();
    display = lv_display_create(width, height);
    frame = calloc((size_t)width * height, 4);
    draw_buffer = calloc((size_t)width * height, 4);
    assert(frame && draw_buffer);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_XRGB8888);
    lv_display_set_buffers(display, draw_buffer, NULL, (size_t)width * height * 4, LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(display, flush);
    esp_openclaw_room_node_config_t board = {
        .display_name = "OpenClaw M5Stack Tab5 Room Node",
        .model_identifier = watch ? "waveshare-esp32-s3-touch-amoled-1.8" : tab5 ? "m5stack-tab5" : "generic-test-board",
        .display = {.start = start_display, .lock = lock_display, .unlock = unlock_display,
            .set_brightness = set_brightness, .native_width = width, .native_height = height,
            .safe_inset = 24, .animated_face = animated, .idle_brightness = 101},
        .audio = {.open = open_audio, .afe_layout = "MR", .record_channels = 4},
    };
    assert(room_board_bind(&board) == ESP_ERR_INVALID_ARG);
    board.display.idle_brightness = idle;
    assert(room_board_bind(&board) == ESP_OK);
    room_ui_set_talk_action_handler(talk_action);
    room_ui_set_agents_action_handler(request_agents);
    room_ui_set_devices_action_handler(request_devices);
    room_ui_set_agent_selection_handler(select_agent);
    room_ui_set_conversation_handler(request_conversation);
    room_ui_init();
    assert(brightness == idle);
    if (tab5) {
        check_tab5_shell(argc == 3 ? argv[2] : NULL);
        check_tab5_agents(argc == 3 ? argv[2] : NULL);
        check_live_talk(argc == 3 ? argv[2] : NULL);
        check_tab5_settings(argc == 3 ? argv[2] : NULL);
        check_devices(argc == 3 ? argv[2] : NULL, true);
        check_tab5_device_navigation(argc == 3 ? argv[2] : NULL);
        lv_deinit();
        free(frame);
        free(draw_buffer);
        puts("PASS tab5: native touch targets, navigation, recipient fencing and call return");
        return 0;
    }
    check_talk_control(watch);
    check_dark_talk_control(watch);
    if (animated) {
        assert(!find_text(lv_screen_active(), "OpenClaw Room Node"));
        room_ui_set(ROOM_UI_LISTENING, NULL);
        assert(room_face_is_visible() && brightness == 40);
        room_ui_set(ROOM_UI_IDLE, NULL);
        assert(brightness == 0);
    } else {
        assert(visible_text("OpenClaw Room Node"));
        lv_obj_t *home = lv_obj_get_parent(find_text(lv_screen_active(), "OpenClaw Room Node"));
        lv_obj_update_layout(lv_screen_active());
        unsigned objects = check_home_tree(home);
        room_ui_facts_t facts = {
            .wifi = ROOM_UI_WIFI_OFFLINE, .gateway = ROOM_UI_GATEWAY_NO_SESSION,
            .talk = ROOM_UI_TALK_WAITING,
        };
        room_ui_store_facts(&facts);
        room_ui_set(ROOM_UI_CONNECTING, "Wi-Fi");
        assert(visible_text("Gateway  Pairing required") && visible_text("Talk  Waiting for operator"));
        assert(visible_text("OpenClaw Room Node"));
        deny_display = true;
        facts.wifi = ROOM_UI_WIFI_CONNECTED;
        facts.gateway = ROOM_UI_GATEWAY_CONNECTED;
        facts.talk = ROOM_UI_TALK_READY;
        room_ui_store_facts(&facts);
        room_ui_refresh();
        assert(visible_text("Wi-Fi  Offline"));
        facts.wifi = ROOM_UI_WIFI_OFFLINE;
        room_ui_store_facts(&facts);
        room_ui_refresh();
        deny_display = false;
        fire_timer("ui_repaint");
        assert(visible_text("Wi-Fi  Offline") && visible_text("Gateway  Connected") && visible_text("Talk  Ready"));
        room_ui_set(ROOM_UI_IDLE, NULL);
        for (int i = 0; i < 100; ++i) room_ui_refresh();
        assert(check_home_tree(home) == objects && lv_anim_count_running() == 0);
        snapshot(argc == 3 ? argv[2] : NULL);

        const char *setup_details[] = {
            "USB console:\ngateway setup-code",
            "USB console:\nwifi set + setup-code",
        };
        for (size_t i = 0; i < sizeof(setup_details) / sizeof(*setup_details); ++i) {
            room_ui_set(ROOM_UI_SETUP, setup_details[i]);
            assert(visible_text(setup_details[i]) && visible_text("OpenClaw Room Node"));
            assert(visible_text("Gateway  Connected") && visible_text("Talk  Ready"));
            assert(check_home_tree(home) == objects);
            lv_area_t detail_area, talk_area;
            lv_obj_get_coords(find_text(home, setup_details[i]), &detail_area);
            lv_obj_get_coords(find_text(home, "Talk  Ready"), &talk_area);
            assert(detail_area.y1 > talk_area.y2 && detail_area.y2 < height);
            room_diagnostics_open();
            assert(!visible_text(setup_details[i]));
            room_diagnostics_close();
            assert(visible_text(setup_details[i]));
            room_ui_set(ROOM_UI_IDLE, NULL);
            assert(!visible_text(setup_details[i]) && brightness == idle);
        }
        room_ui_set(ROOM_UI_ERROR, "Talk setup failed");
        room_ui_store_facts(&facts);
        room_ui_refresh();
        assert(visible_text("Talk setup failed") && visible_text("Talk  Ready"));
        assert(check_home_tree(home) == objects);
        lv_area_t error_area, talk_area;
        lv_obj_get_coords(find_text(home, "Talk setup failed"), &error_area);
        lv_obj_get_coords(find_text(home, "Talk  Ready"), &talk_area);
        assert(error_area.y1 > talk_area.y2);
        if (argc == 3) {
            char error_path[1024];
            assert(snprintf(error_path, sizeof(error_path), "%s.error.ppm", argv[2]) < (int)sizeof(error_path));
            snapshot(error_path);
        }
        unsigned old_toggles = toggles;
        lv_obj_send_event(lv_screen_active(), LV_EVENT_CLICKED, NULL);
        assert(toggles == old_toggles + 1);
        unsigned holds_before = holds;
        lv_obj_send_event(lv_screen_active(), LV_EVENT_LONG_PRESSED, NULL);
        assert(holds == holds_before + 1 && !visible_text("OpenClaw Room Node") && brightness == ROOM_CANVAS_ACTIVE_BRIGHTNESS);
        assert(!visible_text("Talk setup failed"));
        room_diagnostics_close();
        assert(visible_text("Talk setup failed"));
        room_ui_set(ROOM_UI_IDLE, NULL);
        fire_timer("text_hint");
        assert(!visible_text("Talk setup failed"));
        assert(visible_text("OpenClaw Room Node") && brightness == idle);

        assert(room_ui_camera_indicator_begin() == ESP_OK);
        room_ui_refresh();
        assert(brightness >= 40);
        canvas_active = true;
        room_ui_set(ROOM_UI_SPEAKING, NULL);
        assert(!visible_text("OpenClaw Room Node") && brightness == ROOM_CANVAS_ACTIVE_BRIGHTNESS);
        lv_obj_t *camera = find_text(lv_layer_top(), LV_SYMBOL_EYE_OPEN " Camera active");
        assert(camera && lv_obj_get_child(lv_layer_top(), -1) == camera);
        canvas_action(ROOM_CANVAS_ACTION_RENDER_CHANGED, 0);
        room_diagnostics_open();
        assert(lv_obj_get_child(lv_layer_top(), -1) == camera);
        room_diagnostics_close();
        canvas_active = false;
        room_ui_set(ROOM_UI_IDLE, NULL);
        assert(visible_text("OpenClaw Room Node") && brightness >= 40);
        room_ui_camera_indicator_end();
        assert(brightness == idle);
        room_ui_show_face_hint(1000);
        assert(brightness == 18);
        fire_timer("text_hint");
        assert(brightness == idle);
    }
    if (watch) {
        check_watch_home(argc == 3 ? argv[2] : NULL);
        check_watch_status(argc == 3 ? argv[2] : NULL);
        check_watch_navigation(argc == 3 ? argv[2] : NULL);
        check_watch_content_space(argc == 3 ? argv[2] : NULL);
        check_watch_live_call(argc == 3 ? argv[2] : NULL);
        check_watch_primary(argc == 3 ? argv[2] : NULL);
        check_watch_call_return();
        check_watch_connection(argc == 3 ? argv[2] : NULL);
        check_watch_agents(argc == 3 ? argv[2] : NULL);
        check_watch_agent_detail(argc == 3 ? argv[2] : NULL);
        check_watch_conversations(argc == 3 ? argv[2] : NULL);
        check_watch_creation(argc == 3 ? argv[2] : NULL);
        check_watch_home_gesture();
        check_devices(argc == 3 ? argv[2] : NULL, false);
        check_watch_display_settings(argc == 3 ? argv[2] : NULL);
        check_watch_messaging(argc == 3 ? argv[2] : NULL);
        check_watch_voice(argc == 3 ? argv[2] : NULL);
        check_watch_reading_size(argc == 3 ? argv[2] : NULL);
        check_watch_density(argc == 3 ? argv[2] : NULL);
        check_watch_help(argc == 3 ? argv[2] : NULL);
        check_live_talk(argc == 3 ? argv[2] : NULL);
        check_watch_phone_setup();
        // This isolated fixture replaces and destroys the mascot singleton.
        check_watch_repaint();
    }
    assert(room_board_display_brightness_set(0) == ESP_OK && brightness == 0);
    assert(display_depth == 0 && critical_depth == 0);
    lv_deinit();
    free(frame);
    free(draw_buffer);
    printf("PASS %s: state, power, layering and rendered bounds\n", argv[1]);
    return 0;
}
