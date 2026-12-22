// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

// ESP-IDF dispatches --help like an ordinary argument, even for commands that write.
static inline bool esp_openclaw_repl_help(int argc, char **argv, const char *usage)
{
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--help") != 0) continue;
        printf("usage: %s\n", usage);
        return true;
    }
    return false;
}

static inline bool esp_openclaw_repl_blank(const char *value)
{
    return value[strspn(value, " \t\n\r\v\f")] == '\0';
}
