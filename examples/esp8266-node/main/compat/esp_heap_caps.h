// SPDX-License-Identifier: Apache-2.0
#pragma once
#include_next "esp_heap_caps.h"
typedef struct { size_t total_free_bytes, largest_free_block; } multi_heap_info_t;
static inline void heap_caps_get_info(multi_heap_info_t *info, uint32_t caps)
{
    info->total_free_bytes = heap_caps_get_free_size(caps);
    /* Not exposed by this SDK. Never report total free as the largest block. */
    info->largest_free_block = 0;
}
