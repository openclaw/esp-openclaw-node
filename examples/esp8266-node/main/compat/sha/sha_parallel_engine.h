// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdlib.h>
#include "esp_sha.h"
/* IDF 3 on LX106 exposes the SHA-256 context API, not the ESP32 SHA peripheral. */
enum { SHA2_256 = 256 };
static inline void esp_sha(int alg, const void *src, size_t len, uint8_t *digest)
{
    esp_sha256_t ctx;
    if (alg != SHA2_256 || esp_sha256_init(&ctx) ||
        esp_sha256_update(&ctx, src, len) || esp_sha256_finish(&ctx, digest)) {
        abort();
    }
}
