// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

// One exact endpoint and its public, self-issued leaf. Never learn a pin
// from a network connection or from a setup code.
typedef struct {
    char uri[128];
    char name[64];
    uint16_t length;
    uint8_t der[1280];
} oc_anchor_t;

esp_err_t oc_anchor_load(oc_anchor_t *anchor);
bool oc_anchor_store(const char *uri, const char *encoded, const char *name);
const char *oc_trusted_uri(void);
