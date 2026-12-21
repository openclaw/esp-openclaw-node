/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>

/* A length-delimited string must also survive conversion to a C string. */
static inline bool esp_openclaw_utf8_valid(const char *text, size_t length)
{
    for (size_t i = 0; i < length;) {
        unsigned char first = (unsigned char)text[i++];
        if (first == 0) return false;
        if (first < 0x80) continue;
        size_t tail = first >= 0xc2 && first <= 0xdf ? 1 :
            first >= 0xe0 && first <= 0xef ? 2 : first >= 0xf0 && first <= 0xf4 ? 3 : 0;
        if (tail == 0 || tail > length - i) return false;
        unsigned char second = (unsigned char)text[i];
        if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second >= 0xa0) ||
            (first == 0xf0 && second < 0x90) || (first == 0xf4 && second >= 0x90)) return false;
        for (size_t j = 0; j < tail; ++j) {
            if (((unsigned char)text[i++] & 0xc0) != 0x80) return false;
        }
    }
    return true;
}
