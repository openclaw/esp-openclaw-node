// SPDX-License-Identifier: Apache-2.0
#include <stdlib.h>
#include <string.h>
#include <wslay/wslay.h>
#include "link.h"
#include "project.h"

struct oc_link {
    oc_link_ops_t io;
    wslay_frame_context_ptr codec;
    oc_project_t json;
    size_t frame_bytes;
    bool text_open, failed;
    uint8_t ctrl[125];
};

static ssize_t read_some(uint8_t *buf, size_t size, int flags, void *arg)
{
    (void)flags;
    oc_link_t *link = arg;
    int got = link->io.read(link->io.user, buf, size);
    if (got < 0 || (size_t)got > size) link->failed = true;
    return link->failed ? -1 : got;
}

static ssize_t write_all(const uint8_t *buf, size_t size, int flags, void *arg)
{
    (void)flags;
    oc_link_t *link = arg;
    int wrote = link->io.write(link->io.user, buf, size);
    return wrote >= 0 && (size_t)wrote == size ? wrote : -1;
}

static int mask(uint8_t *buf, size_t size, void *arg)
{
    oc_link_t *link = arg;
    link->io.random(buf, size);
    return 0;
}

oc_link_t *oc_link_new(const oc_link_ops_t *io)
{
    if (!io || !io->read || !io->write || !io->random || !io->control || !io->message) return NULL;
    oc_link_t *link = calloc(1, sizeof(*link));
    if (!link) return NULL;
    link->io = *io;
    struct wslay_frame_callbacks callbacks = {
        .recv_callback = read_some, .send_callback = write_all, .genmask_callback = mask,
    };
    if (wslay_frame_context_init(&link->codec, &callbacks, link)) {
        free(link);
        return NULL;
    }
    return link;
}

void oc_link_free(oc_link_t *link)
{
    if (!link) return;
    wslay_frame_context_free(link->codec);
    memset(link, 0, sizeof(*link));
    free(link);
}

bool oc_link_send(oc_link_t *link, int opcode, const uint8_t *data, size_t n)
{
    if (n > OC_TEXT_LIMIT || (!data && n) ||
        (opcode != WSLAY_TEXT_FRAME && opcode != WSLAY_PING && opcode != WSLAY_PONG))
        return false;
    struct wslay_frame_iocb frame = {
        .fin = 1, .opcode = opcode, .mask = 1, .payload_length = n,
        .data = data, .data_length = n,
    };
    return wslay_frame_send(link->codec, &frame) == (ssize_t)n;
}

bool oc_link_partial(const oc_link_t *link)
{
    return link->text_open || link->frame_bytes;
}

bool oc_link_poll(oc_link_t *link)
{
    struct wslay_frame_iocb frame;
    ssize_t n = wslay_frame_recv(link->codec, &frame);
    if (link->failed) return false;
    if (n == WSLAY_ERR_WANT_READ) return true;
    if (n < 0 || frame.rsv || frame.mask || frame.payload_length > OC_WIRE_LIMIT ||
        link->frame_bytes + (size_t)n > frame.payload_length) return false;

    bool first = link->frame_bytes == 0;
    bool last = link->frame_bytes + (size_t)n == frame.payload_length;
    size_t offset = link->frame_bytes;
    link->frame_bytes = last ? 0 : offset + (size_t)n;
    if (wslay_is_ctrl_frame(frame.opcode)) {
        if ((frame.opcode != WSLAY_PING && frame.opcode != WSLAY_PONG) ||
            frame.payload_length > sizeof(link->ctrl) || !frame.fin) return false;
        if (n) memcpy(link->ctrl + offset, frame.data, (size_t)n);
        return !last || link->io.control(link->io.user, frame.opcode,
                                         link->ctrl, (size_t)frame.payload_length);
    }
    if (first) {
        if (link->text_open ? frame.opcode != WSLAY_CONTINUATION_FRAME
                            : frame.opcode != WSLAY_TEXT_FRAME) return false;
        if (frame.payload_length > OC_WIRE_LIMIT - link->json.total) return false;
        link->text_open = true;
    }
    if (!oc_project_feed(&link->json, frame.data, (size_t)n)) return false;
    if (!last || !frame.fin) return true;

    if (!oc_project_finish(&link->json)) return false;
    bool ok = link->io.message(link->io.user, link->json.text, link->json.length);
    link->text_open = false;
    oc_project_clear(&link->json);
    return ok;
}
