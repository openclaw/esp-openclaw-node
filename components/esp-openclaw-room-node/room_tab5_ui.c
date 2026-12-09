#include "room_tab5_ui.h"

#include "esp_openclaw_avatar.h"
#include "room_tab5_layout.h"
#include "openclaw_connection_details.h"
#include "room_voice_view.h"

#include <stdio.h>

enum { INK = 0xf1ede5, MUTED = 0xb1aaa0, BACKGROUND = 0x1c1b19, SURFACE = 0x292723 };
static lv_obj_t *root, *heading, *status, *body, *back, *identity, *avatar, *reconnect;
static lv_obj_t *menu_rows[7];
static lv_image_dsc_t avatar_sources[3];
static lv_obj_t *menu_list;
static lv_obj_t *connection_body, *connection_text, *connection_status, *connection_setup;
static bool connection_active;
/* Hold-to-record action row shares the Talk pill's slot at the bottom of
 * Home; the review panel owns the content area, matching the watch layout. */
static lv_obj_t *voice_button, *discard_button, *send_button, *send_label;
static lv_obj_t *quick_send_button, *quick_send_label;
static lv_obj_t *review_panel, *review_heading, *review_recipient, *review_notice, *review_body, *review_text;
static uint32_t review_generation;
static room_voice_state_t review_state;

static void refresh_connection(lv_timer_t *timer)
{
    (void)timer;
    if (!connection_active || !lv_obj_is_visible(connection_body) || room_board_display_is_dark()) return;
    esp_openclaw_node_wifi_status_t wifi;
    esp_openclaw_node_wifi_get_status(&wifi);
    char details[384];
    openclaw_wifi_details_format(details, sizeof(details), &wifi);
    if (strcmp(lv_label_get_text(connection_text), details) != 0)
        lv_label_set_text(connection_text, details);
    lv_obj_update_layout(connection_text);
    lv_obj_set_y(connection_setup, lv_obj_get_height(connection_text) + 32);
}

static const lv_font_t *body_font(void)
{
#if LV_FONT_MONTSERRAT_28
    return &lv_font_montserrat_28;
#else
    return &lv_font_montserrat_14;
#endif
}

static lv_obj_t *label(lv_obj_t *parent, const char *text, int x, int y, int width)
{
    lv_obj_t *obj = lv_label_create(parent);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_width(obj, width);
    lv_obj_set_style_text_font(obj, body_font(), 0);
    lv_obj_set_style_text_color(obj, lv_color_hex(INK), 0);
    lv_label_set_long_mode(obj, LV_LABEL_LONG_WRAP);
    lv_label_set_text(obj, text);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return obj;
}

static lv_obj_t *button(const char *text, int x, int y, int width,
    room_watch_page_t page, lv_event_cb_t handler)
{
    lv_obj_t *obj = lv_obj_create(root);
    lv_obj_remove_style_all(obj);
    lv_obj_set_pos(obj, x, y);
    /* 96 native pixels = 8.3 mm on the nominal 110.69 mm wide display. */
    lv_obj_set_size(obj, width, 96);
    lv_obj_set_style_bg_color(obj, lv_color_hex(SURFACE), 0);
    lv_obj_set_style_bg_color(obj, lv_color_hex(0x3c3933), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, 20, 0);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(obj, handler, LV_EVENT_ALL, (void *)(intptr_t)page);
    lv_obj_t *text_obj = label(obj, text, 24, 0, width - 48);
    lv_obj_align(text_obj, LV_ALIGN_LEFT_MID, 24, 0);
    return obj;
}

void room_tab5_ui_create(lv_obj_t *parent, lv_event_cb_t navigation,
    lv_event_cb_t voice_handler, lv_event_cb_t discard_handler,
    lv_event_cb_t send_handler, lv_event_cb_t quick_send_handler)
{
    root = lv_obj_create(parent);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_color(root, lv_color_hex(BACKGROUND), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    status = label(parent, "", 64, 24, 1152);
    lv_obj_set_style_text_color(status, lv_color_hex(MUTED), 0);
    back = button(LV_SYMBOL_LEFT " Home", 64, 80, 256, ROOM_WATCH_BACK, navigation);
    button(LV_SYMBOL_BARS " Menu", 944, 80, 272, ROOM_WATCH_MENU, navigation);
    reconnect = button(LV_SYMBOL_WIFI "  Connection", 320, 552, 640, ROOM_WATCH_CONNECTION, navigation);
    lv_obj_set_height(reconnect, 104);
    identity = label(root, "Default agent", 64, 108, 820);
    avatar = lv_image_create(root);
    lv_obj_set_pos(avatar, 560, 184);
    lv_obj_set_size(avatar, 160, 160);
    lv_image_set_inner_align(avatar, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_remove_flag(avatar, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    for (int kind = ESP_OPENCLAW_AVATAR_FOX; kind <= ESP_OPENCLAW_AVATAR_LOBSTER; ++kind) {
        avatar_sources[kind] = (lv_image_dsc_t){
            .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_ARGB8888,
                .w = ESP_OPENCLAW_AVATAR_SIZE, .h = ESP_OPENCLAW_AVATAR_SIZE,
                .stride = ESP_OPENCLAW_AVATAR_SIZE * 4},
            .data_size = ESP_OPENCLAW_AVATAR_SIZE * ESP_OPENCLAW_AVATAR_SIZE * 4,
            .data = esp_openclaw_avatar_pixels(kind),
        };
    }
    heading = label(root, "Ready when you are.", 160, 368, 960);
    lv_obj_set_style_text_align(heading, LV_TEXT_ALIGN_CENTER, 0);
    body = label(root, "", 160, 424, 960);
    lv_obj_set_style_text_color(body, lv_color_hex(MUTED), 0);
    lv_obj_set_style_text_align(body, LV_TEXT_ALIGN_CENTER, 0);
    menu_list = lv_obj_create(root);
    lv_obj_remove_style_all(menu_list);
    lv_obj_set_pos(menu_list, 160, 208);
    lv_obj_set_size(menu_list, 960, 448);
    lv_obj_set_scroll_dir(menu_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(menu_list, LV_SCROLLBAR_MODE_AUTO);
    menu_rows[0] = button(LV_SYMBOL_CALL "  Talk to agent", 160, 208, 960, ROOM_WATCH_CALL, navigation);
    menu_rows[1] = button(LV_SYMBOL_WIFI "  Connection", 160, 320, 960, ROOM_WATCH_CONNECTION, navigation);
    menu_rows[2] = button(LV_SYMBOL_IMAGE "  Canvas", 160, 432, 960, ROOM_WATCH_CANVAS, navigation);
    menu_rows[3] = button(LV_SYMBOL_LIST "  Agents", 160, 544, 960, ROOM_WATCH_AGENTS, navigation);
    menu_rows[4] = button(LV_SYMBOL_ENVELOPE "  Conversations", 160, 656, 960, ROOM_WATCH_CONVERSATIONS, navigation);
    menu_rows[5] = button(LV_SYMBOL_CHARGE "  Devices", 160, 768, 960, ROOM_WATCH_DEVICES, navigation);
    menu_rows[6] = button(LV_SYMBOL_SETTINGS "  Settings", 160, 880, 960, ROOM_WATCH_SETTINGS, navigation);
    for (unsigned i = 0; i < 7; ++i) {
        lv_obj_set_parent(menu_rows[i], menu_list);
        lv_obj_set_pos(menu_rows[i], 0, (int)i * 112);
    }
    connection_status = label(root, "", 160, 208, 960);
    connection_body = lv_obj_create(root);
    lv_obj_remove_style_all(connection_body);
    lv_obj_set_pos(connection_body, 160, 320);
    lv_obj_set_size(connection_body, 960, 336);
    lv_obj_set_scroll_dir(connection_body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(connection_body, LV_SCROLLBAR_MODE_AUTO);
    connection_text = label(connection_body, "", 0, 0, 936);
    connection_setup = button(LV_SYMBOL_USB "  USB setup", 0, 0, 960, ROOM_WATCH_HELP_SETUP, navigation);
    lv_obj_set_parent(connection_setup, connection_body);
    lv_timer_create(refresh_connection, 1000, NULL);

    /* Hold-to-record row: same slot/size as the Talk pill (640x104, bottom
     * -64). Exact labels/handlers come from the shared voice view and the
     * watch's gesture handlers; only sizing is adapted here. */
    voice_button = button("Hold to record", 320, 552, 640, ROOM_WATCH_HOME, voice_handler);
    lv_obj_set_height(voice_button, 104);
    discard_button = button("Discard", 320, 552, 208, ROOM_WATCH_HOME, discard_handler);
    lv_obj_set_height(discard_button, 104);
    send_button = button("Edit / Review", 544, 552, 416, ROOM_WATCH_HOME, send_handler);
    lv_obj_set_height(send_button, 104);
    send_label = lv_obj_get_child(send_button, 0);
    quick_send_button = button("Send", 736, 552, 384, ROOM_WATCH_HOME, quick_send_handler);
    lv_obj_set_height(quick_send_button, 104);
    lv_obj_set_style_bg_color(quick_send_button, lv_color_hex(0xd45139), 0);
    lv_obj_set_style_bg_color(quick_send_button, lv_color_hex(0xb8422d), LV_STATE_PRESSED);
    lv_obj_set_style_opa(quick_send_button, LV_OPA_40, LV_STATE_DISABLED);
    quick_send_label = lv_obj_get_child(quick_send_button, 0);
    for (int i = 0; i < 4; ++i) {
        lv_obj_t *action = i == 0 ? voice_button : i == 1 ? discard_button : i == 2 ? send_button : quick_send_button;
        lv_obj_t *text_obj = lv_obj_get_child(action, 0);
        lv_obj_set_style_text_align(text_obj, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_center(text_obj);
    }
    lv_obj_set_hidden(voice_button, true);
    lv_obj_set_hidden(discard_button, true);
    lv_obj_set_hidden(send_button, true);
    lv_obj_set_hidden(quick_send_button, true);

    review_panel = lv_obj_create(root);
    lv_obj_remove_style_all(review_panel);
    lv_obj_set_pos(review_panel, 160, 208);
    lv_obj_set_size(review_panel, 960, 328);
    lv_obj_remove_flag(review_panel, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(review_panel, lv_color_hex(SURFACE), 0);
    lv_obj_set_style_bg_opa(review_panel, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(review_panel, 20, 0);
    review_heading = label(review_panel, "Text draft", 24, 24, 912);
    review_recipient = label(review_panel, "", 24, 64, 912);
    lv_obj_set_style_text_color(review_recipient, lv_color_hex(MUTED), 0);
    lv_obj_set_height(review_recipient, 24);
    review_notice = label(review_panel, "", 24, 96, 912);
    lv_obj_set_style_text_color(review_notice, lv_color_hex(MUTED), 0);
    lv_obj_set_height(review_notice, 60);
    review_body = lv_obj_create(review_panel);
    lv_obj_remove_style_all(review_body);
    lv_obj_set_pos(review_body, 24, 104);
    lv_obj_set_size(review_body, 912, 200);
    lv_obj_set_scroll_dir(review_body, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(review_body, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(review_body, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(review_body, lv_color_hex(MUTED), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(review_body, LV_OPA_60, LV_PART_SCROLLBAR);
    review_text = label(review_body, "", 0, 0, 892);
    lv_label_set_long_mode(review_text, LV_LABEL_LONG_WRAP);
    lv_obj_set_hidden(review_panel, true);
}

bool room_tab5_settings_page(room_watch_page_t page)
{
    return page == ROOM_WATCH_SETTINGS || page == ROOM_WATCH_LOCAL_DEVICE || page == ROOM_WATCH_DISPLAY || page == ROOM_WATCH_BRIGHTNESS ||
        page == ROOM_WATCH_READING || page == ROOM_WATCH_DENSITY || page == ROOM_WATCH_MESSAGING ||
        (page >= ROOM_WATCH_HELP && page <= ROOM_WATCH_HELP_STATUS);
}

bool room_tab5_ui_supports(room_watch_page_t page)
{
    return page == ROOM_WATCH_HOME || page == ROOM_WATCH_MENU || page == ROOM_WATCH_CALL ||
        page == ROOM_WATCH_CONNECTION || page == ROOM_WATCH_CANVAS ||
        page == ROOM_WATCH_AGENTS || page == ROOM_WATCH_CONVERSATIONS || page == ROOM_WATCH_DEVICES || room_tab5_settings_page(page);
}

bool room_tab5_ui_review_visible(void)
{
    return review_panel != NULL && lv_obj_is_visible(review_panel);
}

void room_tab5_ui_render(room_watch_page_t page, room_watch_page_t parent, const room_ui_facts_t *facts,
    const room_ui_talk_target_t *target, room_ui_state_t state, const char *detail,
    const room_voice_snapshot_t *voice, bool voice_enabled, bool holding, bool hidden)
{
    if (root == NULL) return;
    bool entering_connection = !connection_active && !hidden && page == ROOM_WATCH_CONNECTION;
    connection_active = !hidden && page == ROOM_WATCH_CONNECTION;
    lv_obj_set_hidden(root, hidden || page == ROOM_WATCH_AGENTS || page == ROOM_WATCH_DEVICES || room_tab5_settings_page(page));
    lv_obj_set_hidden(status, hidden);
    if (hidden) return;
    lv_obj_move_foreground(status);
    bool home = page == ROOM_WATCH_HOME;
    bool menu = page == ROOM_WATCH_MENU;
    bool call = page == ROOM_WATCH_CALL;
    bool connection = page == ROOM_WATCH_CONNECTION;
    bool active = facts->talk == ROOM_UI_TALK_ACTIVE;
    room_voice_view_t view = {0};
    if (voice != NULL) view = room_voice_view(voice, holding);
    bool voice_busy = home && voice != NULL && view.busy;
    bool review = home && voice != NULL && view.review;
    const char *network = facts->wifi == ROOM_UI_WIFI_CONNECTED ? LV_SYMBOL_WIFI " Wi-Fi" : LV_SYMBOL_WARNING " Wi-Fi offline";
    const char *gateway = facts->gateway == ROOM_UI_GATEWAY_CONNECTED ? "Connected" :
        facts->gateway == ROOM_UI_GATEWAY_NO_SESSION ? "Pairing needed" : "Gateway offline";
    lv_label_set_text_fmt(status, "%s    /    %s", network, gateway);
    lv_obj_set_hidden(connection_body, !connection);
    lv_obj_set_hidden(connection_status, !connection);
    if (connection) {
        const char *gateway_states[] = {"Starting", "Connecting", "Connected", "Offline", "Pairing needed"};
        const char *talk_states[] = {"Starting", "Unavailable", "Waiting for access", "Pairing needed", "Ready", "Connecting", "Active", "Stopping"};
        lv_label_set_text_fmt(connection_status, "Gateway: %s    /    Talk: %s",
            (unsigned)facts->gateway < 5 ? gateway_states[facts->gateway] : "Unknown",
            (unsigned)facts->talk < 8 ? talk_states[facts->talk] : "Unknown");
        lv_obj_set_style_text_font(connection_status, room_page_font(), 0);
        lv_obj_set_style_text_font(connection_text, room_page_font(), 0);
        lv_obj_set_height(connection_body, active || facts->talk == ROOM_UI_TALK_CONNECTING ? 200 : 336);
        lv_obj_update_layout(connection_text);
        lv_obj_set_y(connection_setup, lv_obj_get_height(connection_text) + 32);
        if (entering_connection) {
            refresh_connection(NULL);
            lv_obj_scroll_to_y(connection_body, 0, LV_ANIM_OFF);
        }
    }
    lv_obj_set_hidden(back, home);
    const char *back_label = parent == ROOM_WATCH_LOCAL_DEVICE ? LV_SYMBOL_LEFT " This Tab5" :
        parent == ROOM_WATCH_SETTINGS ? LV_SYMBOL_LEFT " Settings" :
        parent == ROOM_WATCH_MENU ? LV_SYMBOL_LEFT " Menu" : LV_SYMBOL_LEFT " Home";
    lv_label_set_text_static(lv_obj_get_child(back, 0), back_label);
    lv_obj_set_hidden(identity, !home || active || facts->talk == ROOM_UI_TALK_CONNECTING || facts->talk == ROOM_UI_TALK_STOPPING ||
        voice_busy || review);
    bool unavailable = facts->talk != ROOM_UI_TALK_READY && facts->talk != ROOM_UI_TALK_ACTIVE &&
        facts->talk != ROOM_UI_TALK_CONNECTING && facts->talk != ROOM_UI_TALK_STOPPING;
    lv_obj_set_hidden(reconnect, !home || !unavailable);
    lv_label_set_text(identity, target->expired ? "Choose an agent in OpenClaw" :
        target->selected ? target->name : "Default agent");
    /* The target is the next call's recipient, not the active call's owner. */
    bool call_open = active || facts->talk == ROOM_UI_TALK_CONNECTING || facts->talk == ROOM_UI_TALK_STOPPING;
    esp_openclaw_avatar_kind_t kind = !call_open && target->selected && !target->expired
        ? target->avatar.kind : ESP_OPENCLAW_AVATAR_LOBSTER;
    bool picture = kind == ESP_OPENCLAW_AVATAR_FOX || kind == ESP_OPENCLAW_AVATAR_LOBSTER;
    lv_obj_set_hidden(avatar, !(home || call) || !picture || voice_busy || review);
    if (picture) lv_image_set_src(avatar, &avatar_sources[kind]);
    lv_obj_set_hidden(menu_list, !menu);
    lv_obj_set_height(menu_list, active || facts->talk == ROOM_UI_TALK_CONNECTING ? 312 : 448);
    lv_obj_set_hidden(heading, menu || review);
    lv_obj_set_hidden(body, menu || connection || review);
    lv_obj_set_pos(heading, connection ? 368 : 160, connection ? 112 : home || call ? 368 : 220);
    lv_obj_set_width(heading, connection ? 544 : 960);
    lv_obj_set_y(body, home || call ? 424 : 284);
    const char *title = page == ROOM_WATCH_CONVERSATIONS ? "Opening your conversation..." : connection ? "Connection" : page == ROOM_WATCH_CANVAS ? "No canvas yet" :
        facts->talk == ROOM_UI_TALK_CONNECTING ? "Connecting your call..." :
        facts->talk == ROOM_UI_TALK_STOPPING ? "Ending your call..." : active ? "Your call is open." :
        state == ROOM_UI_ERROR ? "Something needs attention." : state == ROOM_UI_SETUP ? "Let's get connected." :
        facts->gateway != ROOM_UI_GATEWAY_CONNECTED ? "Let's reconnect." : "Ready when you are.";
    const char *message = detail[0] != '\0' && (state == ROOM_UI_ERROR || state == ROOM_UI_SETUP) ? detail :
        connection ? "Use the USB console to configure Wi-Fi and pair this device with your Gateway." :
        page == ROOM_WATCH_CANVAS ? "Ask your agent to show a canvas on this device." :
        active ? "The microphone stays open until you end the call." :
        facts->talk == ROOM_UI_TALK_UNAVAILABLE ? "Audio unavailable. Check device diagnostics." :
        home && voice != NULL && voice_enabled ? "Hold to record a message, or tap Talk for a live call." :
        "Start a live conversation with your agent.";
    /* Hold-to-record reuses the watch's exact state copy for capture/retry;
     * the review panel (below) owns the content area for draft/transcribing/
     * submitted states instead of this headline. */
    char voice_title[64];
    if (home && voice != NULL && !review) {
        if (voice->state == ROOM_VOICE_STARTING) {
            title = "Opening microphone";
            message = "Release to keep / slide up to discard";
        } else if (voice->state == ROOM_VOICE_RECORDING) {
            snprintf(voice_title, sizeof(voice_title), "Recording: %u.%u s",
                (unsigned)(voice->duration_ms / 1000), (unsigned)(voice->duration_ms / 100 % 10));
            title = voice_title;
            message = "Release to keep / slide up to discard";
        } else if (voice->state == ROOM_VOICE_FINISHING) {
            title = "Finishing recording";
            message = "Keeping your audio on this device";
        } else if (view.retry) {
            title = "Couldn't record";
            message = voice->detail;
        }
    }
    lv_label_set_text(heading, title);
    lv_label_set_text(body, message);

    bool split = home && voice != NULL && view.split;
    bool dual = home && voice != NULL && voice_enabled && !holding && !view.capturing && !review && !split;
    int voice_w = split ? 416 : dual ? 464 : 640;
    lv_obj_set_hidden(voice_button, !home || voice == NULL || ((view.transcribing || view.draft || view.submitted) && !holding));
    lv_obj_set_pos(voice_button, split ? 544 : dual ? 160 : 320, 552);
    lv_obj_set_width(voice_button, voice_w);
    lv_obj_t *voice_text = lv_obj_get_child(voice_button, 0);
    lv_obj_set_width(voice_text, voice_w - 48);
    lv_obj_center(voice_text);
    if (voice != NULL) lv_label_set_text(voice_text, room_voice_view_hold_label(voice, &view));
    lv_obj_set_state(voice_button, LV_STATE_DISABLED, !voice_enabled);
    bool draft_bar = view.draft && !holding;
    int discard_x = draft_bar ? 160 : 320;
    int discard_w = view.transcribing ? 640 : draft_bar ? 240 : 208;
    lv_obj_set_hidden(discard_button, !review);
    lv_obj_set_pos(discard_button, discard_x, 552);
    lv_obj_set_width(discard_button, discard_w);
    lv_obj_t *discard_text = lv_obj_get_child(discard_button, 0);
    lv_obj_set_width(discard_text, discard_w - 48);
    lv_obj_center(discard_text);
    lv_label_set_text(discard_text, room_voice_view_discard_label(&view));
    lv_obj_set_state(discard_button, LV_STATE_DISABLED, view.canceling);
    int send_x = draft_bar ? 424 : 544;
    int send_w = draft_bar ? 288 : 416;
    lv_obj_set_hidden(send_button, !(view.draft || view.submitted) || holding);
    lv_obj_set_pos(send_button, send_x, 552);
    lv_obj_set_width(send_button, send_w);
    lv_obj_set_width(send_label, send_w - 48);
    lv_label_set_text(send_label, draft_bar ? "Edit" : room_voice_view_send_label(&view));
    lv_obj_center(send_label);
    lv_obj_set_state(send_button, LV_STATE_DISABLED, view.sending);
    lv_obj_set_hidden(quick_send_button, !draft_bar);
    lv_obj_set_width(quick_send_label, 384 - 48);
    lv_label_set_text(quick_send_label, "Send");
    lv_obj_center(quick_send_label);
    bool can_quick_send = draft_bar && voice != NULL && voice->can_send && voice->text[0] != '\0';
    lv_obj_set_state(quick_send_button, LV_STATE_DISABLED, !can_quick_send);
    lv_obj_set_hidden(review_panel, !review);
    if (review) {
        lv_label_set_text(review_heading, room_voice_view_review_heading(voice, &view));
        char recipient[96];
        room_voice_view_recipient(voice, &view, recipient, sizeof(recipient));
        lv_label_set_text(review_recipient, recipient);
        bool instruction = view.draft && voice->detail[0] != '\0';
        lv_obj_set_hidden(review_notice, !instruction);
        if (instruction) lv_label_set_text(review_notice, voice->detail);
        lv_obj_set_y(review_body, instruction ? 164 : 104);
        lv_obj_set_height(review_body, instruction ? 140 : 200);
        const char *text = room_voice_view_review_text(voice, &view);
        bool changed = review_generation != voice->generation || review_state != voice->state ||
            strcmp(lv_label_get_text(review_text), text) != 0;
        if (changed) {
            lv_label_set_text(review_text, text);
            lv_obj_scroll_to_y(review_body, 0, LV_ANIM_OFF);
        }
        review_generation = voice->generation;
        review_state = voice->state;
    }
}
