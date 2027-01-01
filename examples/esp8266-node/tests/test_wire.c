// SPDX-License-Identifier: Apache-2.0
// Host tests use the very same codec sources generated for the firmware.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "link.h"
#include "project.h"

// Synthetic octets exercise all three RFC 1918 ranges. No socket is opened.
#define IPV4(a, b, c, d) #a "." #b "." #c "." #d
#define TEST_HOST IPV4(192, 168, 11, 9)
#define TEST_WS "wss://" IPV4(10, 0, 0, 1)

static void endpoints(void)
{
    oc_endpoint_t dst;
    assert(oc_endpoint("wss://" TEST_HOST ":18789", &dst));
    assert(!strcmp(dst.host, TEST_HOST) && dst.port == 18789 && !strcmp(dst.path, "/"));
    assert(oc_endpoint("wss://" IPV4(10, 2, 0, 1) "/api/ws", &dst) && dst.port == 443);
    assert(!strcmp(dst.path, "/api/ws"));
    assert(oc_endpoint("wss://" IPV4(172, 16, 0, 5) ":65535/", &dst));
    assert(oc_endpoint("wss://" IPV4(172, 31, 255, 255), &dst));
    const char *bad[] = {
        "", "ws://" IPV4(192, 168, 1, 2), "wss://example.invalid", "wss://127.0.0.1",
        "wss://" IPV4(172, 15, 255, 255), "wss://" IPV4(172, 32, 0, 1), "wss://1.2.3.4",
        "ws://" TEST_HOST ":18789", "ws://" IPV4(10, 2, 0, 1) "/api/ws",
        TEST_WS ":0", TEST_WS ":65536", "wss://10.00.0.1", "wss://10.1.256.2", "wss://10.0.0",
        TEST_WS "/a\r\nHost: bad", TEST_WS "/?token=x", TEST_WS "@localhost",
        TEST_WS ":8junk", TEST_WS ":/", "wss://" IPV4(192, 168, 1, 2) "/#bad",
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) assert(!oc_endpoint(bad[i], &dst));
#define OK_HDR "HTTP/1.1 101 Switching Protocols\r\nUPGRADE: websocket\r\n" \
               "Connection: keep-alive, Upgrade\r\nSec-WebSocket-Accept: good\r\n"
    char ok[] = OK_HDR "\r\n", wrong[] = OK_HDR "\r\n", dup[] = OK_HDR "Sec-WebSocket-Accept: good\r\n\r\n";
    char ext[] = OK_HDR "Sec-WebSocket-Extensions: permessage-deflate\r\n\r\n";
    char no[] = "HTTP/1.1 200 OK\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: good\r\n\r\n";
    assert(oc_upgrade_valid(ok, "good"));
    assert(!oc_upgrade_valid(wrong, "other") && !oc_upgrade_valid(dup, "good"));
    assert(!oc_upgrade_valid(ext, "good") && !oc_upgrade_valid(no, "good"));
}

static bool project(const char *s)
{
    oc_project_t j;
    oc_project_clear(&j);
    for (; *s; ++s) if (!oc_project_feed(&j, (const uint8_t *)s, 1)) return false;
    return oc_project_finish(&j);
}

#define HELLO "{\"type\":\"res\",\"id\":\"abc\",\"ok\":true,\"payload\":{\"type\":\"hello-ok\","
#define AUTH "\"auth\":{\"role\":\"node\",\"deviceToken\":\"demo\",\"scopes\":[]}"
#define TAIL "\"]},\"controlUiWidgetKinds\":[1],\"features\":{\"x\":true}," AUTH "}}"
#define INTRO HELLO "\"snapshot\":{\"health\":[null,true,false,-10.23e-5,{\"u\":\"\\ud83d\\ude01\"},\""
#define EVENT "{\"type\":\"event\",\"event\":\"node.invoke.request\",\"payload\":{\"paramsJSON\":\"{\\\"pin\\\":2}\"}}"

static void health_tests(void)
{
    char message[OC_TEXT_LIMIT + 512];
    // Cross the retained byte limit in the payload, in each trailing field,
    // and at the final brace. Only a unique health envelope may be dropped.
    for (unsigned n = 3960; n <= 4160; ++n) {
        snprintf(message, sizeof(message),
                 "{\"payload\":{\"key\":\"%0*u\"},\"event\":\"health\",\"type\":\"event\",\"seq\":1}",
                 (int)n, 0u);
        oc_project_t j;
        oc_project_clear(&j);
        for (const char *p = message; *p; ++p)
            assert(oc_project_feed(&j, (const uint8_t *)p, 1));
        assert(oc_project_finish(&j) && j.ignore);
        assert(j.total == strlen(message) && j.length <= OC_TEXT_LIMIT);
        assert(j.health_only == (j.total > OC_TEXT_LIMIT));
    }

    for (int n = 90; n <= 110; ++n) {
        strcpy(message, "{\"payload\":{\"values\":[0");
        for (int i = 1; i < n; ++i) strcat(message, ",1");
        strcat(message, "]},\"type\":\"event\",\"event\":\"health\",\"seq\":3}");
        assert(project(message));
    }

    const char *invalid[] = {
        "\"},\"type\":\"event\",\"event\":\"node.invoke.request\"}",
        "\"},\"type\":\"event\",\"event\":\"health\",\"event\":\"node.invoke.request\"}",
        "\"},\"type\":\"event\",\"event\":\"health\",\"payload\":{}}",
        "\"},\"type\":\"res\",\"event\":\"health\"}",
        "\"},\"type\":\"event\",\"event\":\"health\"} extra",
        "\",\"bad\":1.},\"type\":\"event\",\"event\":\"health\"}",
        "\\ud800\"},\"type\":\"event\",\"event\":\"health\"}",
        "\xc0\x80\"},\"type\":\"event\",\"event\":\"health\"}",
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        snprintf(message, sizeof(message), "{\"payload\":{\"x\":\"%04110u%s", 1u, invalid[i]);
        assert(!project(message));
    }
    assert(!project("{\"type\":\"event\",\"event\":\"health\",\"payload\":false}"));
    assert(project("{\"type\":\"event\",\"event\":\"health\",\"payload\":{\"a\":[[[[[[[[[[1]]]]]]]]]]}}"));
    assert(!project("{\"type\":\"event\",\"event\":\"node.invoke.request\",\"payload\":{\"a\":[[[[[[[[[[1]]]]]]]]]]}}"));
}

static void parser(void)
{
    assert(project("{}"));
    assert(project(EVENT) && project(HELLO AUTH "}}"));
    assert(project("{\"x\" : [1.2E+3, 0.0, -1,{},false,true, null, \"😀\\u00fc\"]}"));
    const char *bad[] = {
        "", "[]",
        "{", "{}{}", "{\"x\":1,}", "{\"x\":[1,]}", "{\"x\":[2 3]}", "{\"x\":-}",
        "{\"x\":1e}", "{\"x\":1.}", "{\"x\":00}", "{\"x\":truee}", "{\"x\":\"\x01\"}",
        "{\"x\":\"\\ud800\"}", "{\"x\":\"\\u0000\"}", "{\"x\":\"\\udc00\"}",
        "{\"x\":\"\xc0\x80\"}", "{\"x\":\"\xf4\x91\x80\x80\"}", "{\"x\":\"\\h\"}",
        "{\"x\":true,\"x\":false}", "{\"payload\":{\"snapshot\":{\"x\":1}}}",
        HELLO "\"auth\":{\"role\":\"operator\",\"deviceToken\":\"demo\"}}}",
        HELLO "\"auth\":{\"role\":\"node\",\"deviceToken\":\"demo\",\"scopes\":[\"operator.admin\"]}}}",
        HELLO "\"auth\":{\"role\":\"node\",\"deviceToken\":\"demo\",\"deviceTokens\":[{}]}}}",
        HELLO "\"auth\":{\"role\":\"node\",\"role\":\"operator\",\"deviceToken\":\"demo\"}}}",
        HELLO "\"auth\":{\"role\":\"node\",\"deviceToken\":\"\"}}}",
        HELLO "\"snapshot\":[0.,false]," AUTH "}}",
        HELLO "\"snapshot\":[\"\\ud800x\"]," AUTH "}}",
        HELLO "\"snapshot\":[\"bad\xc2x\"]," AUTH "}}",
    };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        assert(!project(bad[i]));
    }
    char deep[600] = "{\"x\":[";
    for (size_t i = 0; i < 100; ++i) strcat(deep, "1,");
    strcat(deep, "0]}");
    assert(!project(deep));
    oc_project_t j;
    oc_project_clear(&j);
    assert(!oc_project_feed(&j, NULL, OC_WIRE_LIMIT + 1));
}

typedef struct {
    uint8_t rx[OC_WIRE_LIMIT + 100], tx[OC_TEXT_LIMIT + 32];
    size_t in, out, sent, chunk, reads;
    int events, controls;
    bool fail, short_write;
    oc_link_t *link;
} dummy_t;
static dummy_t wire;

static int receive(void *ctx, uint8_t *buf, size_t n)
{
    dummy_t *d = ctx;
    if (d->fail) return -1;
    if (++d->reads % 7 == 0) return 0; // Would block.
    if (n > d->chunk) n = d->chunk;
    if (n > d->in - d->out) n = d->in - d->out;
    memcpy(buf, d->rx + d->out, n);
    d->out += n;
    return (int)n;
}
static int send_all(void *ctx, const uint8_t *p, size_t n)
{
    dummy_t *d = ctx;
    if (d->short_write) return (int)n - 1;
    assert(n <= sizeof(d->tx) - d->sent);
    memcpy(d->tx + d->sent, p, n);
    d->sent += n;
    return (int)n;
}
static void fill(uint8_t *p, size_t n)
{
    for (size_t i = 0; i < n; ++i) p[i] = (uint8_t)(128 + i);
}
static bool message(void *ctx, const char *s, size_t n)
{
    dummy_t *d = ctx;
    assert(n == strlen(s));
    if (!d->events) {
        assert(n < 250 && strstr(s, AUTH) && strstr(s, "\"snapshot\":{}"));
    } else assert(!strcmp(s, EVENT));
    ++d->events;
    return true;
}
static bool control(void *ctx, int opcode, const uint8_t *p, size_t n)
{
    dummy_t *d = ctx;
    if (opcode == 8) {
        ++d->controls;
        return oc_link_send(d->link, opcode, p, n);
    }
    if (!d->controls) assert(opcode == 9 && n == 3 && !memcmp(p, "abc", n));
    else assert(opcode == 10 && !n);
    ++d->controls;
    return true;
}
static oc_link_t *start(size_t chunk)
{
    memset(&wire, 0, sizeof(wire));
    wire.chunk = chunk;
    oc_link_ops_t ops = { &wire, receive, send_all, fill, message, control };
    oc_link_t *link = oc_link_new(&ops);
    assert(link);
    wire.link = link;
    return link;
}
static void frame(int header, const char *body, size_t n)
{
    assert(wire.in + 10 + n <= sizeof(wire.rx));
    wire.rx[wire.in++] = (uint8_t)header;
    size_t ext = n < 126 ? 0 : n < 65536 ? 2 : 8;
    wire.rx[wire.in++] = !ext ? (uint8_t)n : ext == 2 ? 126 : 127;
    for (size_t i = ext; i > 0; --i)
        wire.rx[wire.in++] = (uint8_t)((uint64_t)n >> (8 * (i-1)));
    memcpy(wire.rx + wire.in, body, n);
    wire.in += n;
}
static void drain(oc_link_t *link, bool valid)
{
    for (size_t i = 0; i < wire.in * 3 + 40; ++i) {
        if (!oc_link_poll(link)) { assert(!valid); return; }
        if (wire.events == 2 && wire.controls == 2 && !oc_link_partial(link)) {
            assert(valid);
            return;
        }
    }
    assert(0 && "stalled or accepted an invalid frame");
}
static void fragmented(size_t chunk)
{
    oc_link_t *link = start(chunk);
    char *big = malloc(120000);
    assert(big);
    memset(big, 'a', 120000);
    frame(0x01, INTRO, strlen(INTRO));
    frame(0x89, "abc", 3);
    frame(0x00, big, 120000);
    frame(0x8a, "", 0);
    frame(0x80, TAIL, strlen(TAIL));
    frame(0x81, EVENT, strlen(EVENT));
    drain(link, true);
    assert(wire.out == wire.in && !oc_link_partial(link));
    assert(oc_link_send(link, 1, (uint8_t *)big, 2401));
    assert(wire.sent == 2409 && wire.tx[0] == 0x81 && wire.tx[1] == 254);
    assert(wire.tx[2] * 256 + wire.tx[3] == 2401);
    for (size_t i = 0; i < 2401; ++i) assert((wire.tx[i+8] ^ wire.tx[4+i%4]) == 'a');
    wire.sent = 0;
    assert(oc_link_send(link, 9, NULL, 0) && wire.sent == 6 && wire.tx[0] == 0x89);
    assert(!oc_link_send(link, 1, (uint8_t *)big, OC_TEXT_LIMIT + 1));
    assert(!oc_link_send(link, 9, (uint8_t *)big, 126));
    wire.short_write = true;
    assert(!oc_link_send(link, 1, (uint8_t *)big, 1));
    free(big);
    oc_link_free(link);
}

static void close_frame(const char *body, size_t n, bool valid)
{
    oc_link_t *link = start(1);
    frame(0x88, body, n);
    drain(link, false); // Close ends polling, with a reply only for a valid frame.
    assert(wire.controls == (int)valid);
    if (valid) {
        assert(wire.sent == n + 6 && wire.tx[0] == 0x88 && wire.tx[1] == (0x80 | n));
        for (size_t i = 0; i < n; ++i)
            assert((wire.tx[6 + i] ^ wire.tx[2 + i % 4]) == (uint8_t)body[i]);
    } else assert(wire.sent == 0);
    oc_link_free(link);
}

static void close_tests(void)
{
    close_frame("", 0, true);
    close_frame("\x03\xe8" "bye", 5, true);
    close_frame("\x03\xe9" "\xc2\xa2", 4, true);
    close_frame("\x0b\xb8", 2, true);
    close_frame("\x03", 1, false);
    close_frame("\x03\xed", 2, false); // reserved 1005
    close_frame("\x03\xee", 2, false);
    close_frame("\x03\xf7", 2, false);
    close_frame("\x13\x88", 2, false);
    close_frame("\x03\xe8\xc0\x80", 4, false);
    close_frame("\x03\xe8\xed\xa0\x80", 5, false);
    char max[126] = {3, (char)232};
    memset(max + 2, 'a', sizeof(max) - 2);
    close_frame(max, 125, true);
    close_frame(max, 126, false);
}

int main(void)
{
    close_tests();
    health_tests();
    endpoints();
    parser();
    const size_t chunks[] = {1, 2, 3, 7, 25, 127, 511, 512, 4096};
    for (size_t i = 0; i < sizeof chunks / sizeof *chunks; ++i) fragmented(chunks[i]);
    const int bad[] = { 0x80, 0x82, 0x8f, 0x09, 0x08, 0x88, 0xc1 };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; ++i) {
        oc_link_t *link = start(5);
        frame(bad[i], "{}", 2);
        drain(link, false);
        oc_link_free(link);
    }
    char big[OC_TEXT_LIMIT + 20];
    memset(big, 'x', sizeof big);
    memcpy(big, "{\"a\":\"", 6);
    oc_link_t *link = start(128);
    frame(0x81, big, sizeof big);
    drain(link, false);
    oc_link_free(link);
    link = start(16);
    wire.fail = true;
    assert(!oc_link_poll(link));
    oc_link_free(link);
    puts("wire: pinned endpoint syntax, upgrade, JSON, node-only hello, 9 fragment sizes, 120 kB snapshot, health bounds, close, ping/pong and masking passed");
}
