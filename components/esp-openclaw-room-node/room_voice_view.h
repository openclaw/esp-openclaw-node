#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "room_voice_draft.h"

/* Layout-independent presentation of the shared voice-draft state. The watch
 * and Tab5 Home layouts paint the same states, labels and review actions. */
typedef struct {
    bool busy;                 /* STARTING or later: Home belongs to the draft. */
    bool capturing;            /* STARTING through FINISHING. */
    bool draft;
    bool canceling;
    bool transcribing;         /* Includes CANCELING. */
    bool transcription_failed;
    bool submitted;            /* SENDING or later. */
    bool sending;
    bool review;               /* The review panel owns the content area. */
    bool retry;                /* The next hold records again. */
    bool split;                /* Discard shares the action row. */
} room_voice_view_t;

room_voice_view_t room_voice_view(const room_voice_snapshot_t *voice, bool holding);
/* Hidden while the review owns the action row, except during a held capture. */
bool room_voice_view_hold_hidden(const room_voice_view_t *view, bool holding);
const char *room_voice_view_hold_label(const room_voice_snapshot_t *voice, const room_voice_view_t *view);
const char *room_voice_view_send_label(const room_voice_view_t *view);
const char *room_voice_view_discard_label(const room_voice_view_t *view);
const char *room_voice_view_review_heading(const room_voice_snapshot_t *voice, const room_voice_view_t *view);
const char *room_voice_view_review_text(const room_voice_snapshot_t *voice, const room_voice_view_t *view);
/* Fills recipient as "<name> / Not sent" until the draft is submitted. */
void room_voice_view_recipient(const room_voice_snapshot_t *voice, const room_voice_view_t *view,
                               char *recipient, size_t size);
/* Home headline while not reviewing. Returns false when the draft has nothing
 * to add and the layout keeps its own connection or Talk text. */
bool room_voice_view_headline(const room_voice_snapshot_t *voice, const room_voice_view_t *view, bool voice_enabled,
                              char *buffer, size_t size, const char **title, const char **subtitle);
