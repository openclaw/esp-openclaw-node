// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <stdlib.h>
#include "mbedtls/sha256.h"
enum { SHA2_256 = 256 };
static inline void esp_sha(int alg, const void *src, size_t len, uint8_t *digest)
{
    if (alg != SHA2_256 || mbedtls_sha256(src, len, digest, 0)) abort();
}
