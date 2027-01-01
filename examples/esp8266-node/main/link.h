// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char host[16];
    uint16_t port;
    char path[96];
} oc_endpoint_t;
bool oc_endpoint(const char *uri, oc_endpoint_t *out);
bool oc_upgrade_valid(char *headers, const char *expected);

typedef struct {
    void *user;
    int (*read)(void *, uint8_t *, size_t);
    int (*write)(void *, const uint8_t *, size_t);
    void (*random)(uint8_t *, size_t);
    bool (*message)(void *, const char *, size_t);
    bool (*control)(void *, int, const uint8_t *, size_t);
} oc_link_ops_t;
typedef struct oc_link oc_link_t;
oc_link_t *oc_link_new(const oc_link_ops_t *ops);
void oc_link_free(oc_link_t *link);
bool oc_link_send(oc_link_t *link, int opcode, const uint8_t *data, size_t length);
bool oc_link_poll(oc_link_t *link);
bool oc_link_partial(const oc_link_t *link);
