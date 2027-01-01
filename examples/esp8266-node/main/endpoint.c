// SPDX-License-Identifier: Apache-2.0
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "link.h"

static bool decimal(const char **p, unsigned max, unsigned *value)
{
    const char *start = *p;
    unsigned n = 0;
    while (**p >= '0' && **p <= '9') {
        if (*p != start && !n) return false;
        n = n * 10 + *(*p)++ - '0';
        if (n > max) return false;
    }
    *value = n;
    return *p != start;
}

bool oc_endpoint(const char *uri, oc_endpoint_t *out)
{
    // Stock private-LAN ws:// profile. Do not silently downgrade a wss://
    // setup code or forward a plaintext credential to a public address.
    if (!uri || !out || strncmp(uri, "ws://", 5)) return false;
    const char *p = uri + 5;
    unsigned ip[4], port = 80;
    for (unsigned i = 0; i < 4; ++i) {
        if (!decimal(&p, 255, &ip[i]) || (i < 3 && *p++ != '.')) return false;
    }
    if (!(ip[0] == 10 || (ip[0] == 172 && ip[1] >= 16 && ip[1] <= 31) ||
          (ip[0] == 192 && ip[1] == 168))) return false;
    size_t n = (size_t)(p - (uri + 5));
    if (n >= sizeof(out->host)) return false;
    memcpy(out->host, uri + 5, n);
    out->host[n] = 0;
    if (*p == ':') {
        ++p;
        if (!decimal(&p, 65535, &port) || !port) return false;
    }
    out->port = (uint16_t)port;
    if (!*p) p = "/";
    if (*p != '/' || strlen(p) >= sizeof(out->path)) return false;
    for (const char *q = p; *q; ++q)
        if ((unsigned char)*q < 0x21 || (unsigned char)*q > 0x7e ||
            *q == '#' || *q == '\\' || *q == '?') return false;
    strcpy(out->path, p);
    return true;
}

static char *trim(char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    char *end = s + strlen(s);
    while (end > s && (end[-1] == ' ' || end[-1] == '\t')) *--end = 0;
    return s;
}

bool oc_upgrade_valid(char *s, const char *expected)
{
    if (!s || !expected || strncmp(s, "HTTP/1.1 101 ", 13)) return false;
    bool upgrade = false, connection = false, accepted = false;
    char *line = strstr(s, "\r\n");
    if (!line) return false;
    for (line += 2; *line; ) {
        char *end = strstr(line, "\r\n");
        if (!end) return false;
        if (end == line) return upgrade && connection && accepted && !end[2];
        *end = 0;
        if (strpbrk(line, "\r\n")) return false;
        char *colon = strchr(line, ':');
        if (!colon || colon == line) return false;
        *colon++ = 0;
        char *value = trim(colon);
        if (!strcasecmp(line, "Upgrade")) {
            if (upgrade || strcasecmp(value, "websocket")) return false;
            upgrade = true;
        } else if (!strcasecmp(line, "Connection")) {
            for (char *p = value; p;) {
                char *next = strchr(p, ',');
                if (next) *next++ = 0;
                if (!strcasecmp(trim(p), "upgrade")) connection = true;
                p = next;
            }
        } else if (!strcasecmp(line, "Sec-WebSocket-Accept")) {
            if (accepted || strcmp(value, expected)) return false;
            accepted = true;
        } else if (!strcasecmp(line, "Sec-WebSocket-Extensions") ||
                   !strcasecmp(line, "Sec-WebSocket-Protocol")) {
            return false; // neither was offered
        }
        line = end + 2;
    }
    return false;
}
