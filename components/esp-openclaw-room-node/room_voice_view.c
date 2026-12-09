#include "room_voice_view.h"

#include <stdio.h>

room_voice_view_t room_voice_view(const room_voice_snapshot_t *voice, bool holding)
{
    room_voice_view_t view = {0};
    if (voice == NULL) return view;
    view.busy = voice->state >= ROOM_VOICE_STARTING;
    view.capturing = voice->state >= ROOM_VOICE_STARTING && voice->state <= ROOM_VOICE_FINISHING;
    view.draft = voice->state == ROOM_VOICE_DRAFT;
    view.canceling = voice->state == ROOM_VOICE_CANCELING;
    view.transcribing = voice->state == ROOM_VOICE_TRANSCRIBING || view.canceling;
    view.transcription_failed = voice->state == ROOM_VOICE_TRANSCRIPTION_ERROR;
    view.submitted = voice->state >= ROOM_VOICE_SENDING;
    view.sending = voice->state == ROOM_VOICE_SENDING;
    view.review = (view.draft || view.transcribing || view.transcription_failed || view.submitted) && !holding;
    view.retry = voice->state == ROOM_VOICE_ERROR || view.transcription_failed;
    view.split = (view.draft || view.transcription_failed) && !holding;
    return view;
}

bool room_voice_view_hold_hidden(const room_voice_view_t *view, bool holding)
{
    return (view->transcribing || view->draft || view->submitted) && !holding;
}

const char *room_voice_view_hold_label(const room_voice_snapshot_t *voice, const room_voice_view_t *view)
{
    return view->split || view->retry ? "Hold to record again" :
        voice != NULL && voice->state == ROOM_VOICE_FINISHING ? "Finishing..." :
        view->busy && !view->retry ? "Release to keep" : "Hold to record";
}

const char *room_voice_view_send_label(const room_voice_view_t *view)
{
    return view->sending ? "Sending..." : view->submitted ? "Conversations" : "Edit / Review";
}

const char *room_voice_view_discard_label(const room_voice_view_t *view)
{
    return view->canceling ? "Canceling..." : view->transcribing ? "Cancel" : view->submitted ? "Done" : "Discard";
}

const char *room_voice_view_review_heading(const room_voice_snapshot_t *voice, const room_voice_view_t *view)
{
    return view->sending ? "Sending" : view->submitted ?
        voice->state == ROOM_VOICE_ACCEPTED ? "Accepted" : voice->state == ROOM_VOICE_SENT ? "Sent" :
        voice->state == ROOM_VOICE_SEND_UNKNOWN ? "Check delivery" : "Turn stopped" :
        view->canceling ? "Canceling" : view->transcribing ? "Transcribing" :
        view->transcription_failed ? "Couldn't transcribe" : "Text draft";
}

const char *room_voice_view_review_text(const room_voice_snapshot_t *voice, const room_voice_view_t *view)
{
    return view->draft ? voice->text : view->submitted || view->transcription_failed ? voice->detail :
        view->canceling ? "Discarding this recording." :
        "Turning your recording into text.\n\nNothing is sent to your agent. Review the text when it is ready.";
}

void room_voice_view_recipient(const room_voice_snapshot_t *voice, const room_voice_view_t *view,
                               char *recipient, size_t size)
{
    snprintf(recipient, size, "%s%s", voice->recipient, view->submitted ? "" : " / Not sent");
}

bool room_voice_view_headline(const room_voice_snapshot_t *voice, const room_voice_view_t *view, bool voice_enabled,
                              char *buffer, size_t size, const char **title, const char **subtitle)
{
    if (voice == NULL) return false;
    if (voice->state == ROOM_VOICE_STARTING) {
        *title = "Opening microphone";
        *subtitle = "Release to keep / slide up to discard";
    } else if (voice->state == ROOM_VOICE_RECORDING || view->draft) {
        snprintf(buffer, size, "%s: %u.%u s", view->draft ? "Audio draft" : "Recording",
            (unsigned)(voice->duration_ms / 1000), (unsigned)(voice->duration_ms / 100 % 10));
        *title = buffer;
        *subtitle = view->draft ? "Not sent. Discarded when you leave." : "Release to keep / slide up to discard";
    } else if (voice->state == ROOM_VOICE_FINISHING) {
        *title = "Finishing recording";
        *subtitle = "Keeping your audio on this device";
    } else if (view->retry) {
        *title = "Couldn't record";
        *subtitle = voice->detail;
    } else if (voice_enabled) {
        *title = "Ready when you are";
        *subtitle = "";
    } else return false;
    return true;
}
