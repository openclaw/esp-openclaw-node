#pragma once

#include "room_watch_navigation.h"

/* Native 1280 x 720 landscape renderer. The controller owns input and state.
 * Hold-to-record reuses the watch's voice handlers and review states; only
 * sizing and placement are adapted for the larger panel. */
void room_tab5_ui_create(lv_obj_t *parent, lv_event_cb_t navigation,
    lv_event_cb_t voice_handler, lv_event_cb_t discard_handler,
    lv_event_cb_t send_handler, lv_event_cb_t quick_send_handler);
bool room_tab5_ui_supports(room_watch_page_t page);
bool room_tab5_settings_page(room_watch_page_t page);
/* Review owns the content area; the controller hides the mascot and hints. */
bool room_tab5_ui_review_visible(void);
void room_tab5_ui_render(room_watch_page_t page, room_watch_page_t parent, const room_ui_facts_t *facts,
    const room_ui_talk_target_t *target, room_ui_state_t state, const char *detail,
    const room_voice_snapshot_t *voice, bool voice_enabled, bool holding, bool hidden);
