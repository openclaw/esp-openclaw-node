// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define OC_WIRE_LIMIT (256u * 1024u)
#define OC_TEXT_LIMIT 4096u
#define OC_DEPTH 40

// The gateway's snapshot can exceed the free DRAM of the entire device.
// Only hello metadata and ignored health payloads may be reduced.
typedef struct {
    char text[OC_TEXT_LIMIT + 1];
    size_t length, total, key_start;
    size_t payload_start, payload_end;
    unsigned payload_tokens;
    uint8_t stack[OC_DEPTH];
    unsigned tokens, depth, skip, string_state, unicode, high, utf_count, utf_need;
    unsigned number;
    const char *literal;
    char utf[4];
    bool key, discard_next, payload_next, payload, reduced, done, health_only, ignore;
} oc_project_t;

void oc_project_clear(oc_project_t *);
bool oc_project_feed(oc_project_t *, const uint8_t *, size_t);
bool oc_project_finish(oc_project_t *);
