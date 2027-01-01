// SPDX-License-Identifier: Apache-2.0
// The ESP32 example uses cJSON's valueint. Reject fractional numbers before
// they can truncate to a *different physical pin*, and reject unsupported pulls.
#include <string.h>
#include "esp_openclaw_node_example_json.h"
#include "esp_openclaw_node_handshake.h"
#include "pins.h"

static bool unique_keys(const cJSON *object)
{
    for (const cJSON *a = object->child; a; a = a->next)
        for (const cJSON *b = a->next; b; b = b->next)
            if (!strcmp(a->string, b->string)) return false;
    return true;
}

// The I/O surface takes small unsigned integers. Validate their spelling
// before cJSON rounds a float (e.g. 2.00000000000000001 or 1e-400).
// Quoted strings and escapes were already validated by the stock parser.
static bool integer_tokens(const char *s)
{
    bool quoted = false;
    while (*s) {
        char c = *s++;
        if (quoted && c == '\\') {
            if (!*s) return false;
            ++s;
        } else if (c == '"') {
            quoted = !quoted;
        } else if (!quoted && (c == '-' || c == '+' || c == '.')) {
            return false;
        } else if (!quoted && c >= '0' && c <= '9') {
            if (c == '0' && *s >= '0' && *s <= '9') return false;
            while (*s >= '0' && *s <= '9') ++s;
            if (!*s || !strchr(",}] \t\r\n", *s)) return false;
        }
    }
    return !quoted;
}

esp_err_t oc_parse_io_params(const char *json, cJSON **params, esp_openclaw_node_error_t *error)
{
    *params = NULL;
    if (!json || strlen(json) > 256 ||
        !esp_openclaw_node_json_strings_valid(json, strlen(json)) || !integer_tokens(json))
        goto invalid;
    *params = cJSON_ParseWithOpts(json, NULL, true);
    if (!cJSON_IsObject(*params) || !unique_keys(*params)) goto invalid;
    const cJSON *pin = cJSON_GetObjectItemCaseSensitive(*params, "pin");
    const cJSON *level = cJSON_GetObjectItemCaseSensitive(*params, "level");
    const cJSON *up = cJSON_GetObjectItemCaseSensitive(*params, "pullUp");
    const cJSON *down = cJSON_GetObjectItemCaseSensitive(*params, "pullDown");
    if (pin && (!cJSON_IsNumber(pin) || pin->valuedouble != pin->valueint ||
                !oc_gpio_allowed(pin->valueint))) goto invalid;
    if (level && !cJSON_IsBool(level) && (!cJSON_IsNumber(level) ||
                 (level->valuedouble != 0 && level->valuedouble != 1))) goto invalid;
    if ((up && !cJSON_IsBool(up)) || (down && !cJSON_IsBool(down)) ||
        (pin && !oc_pulls_supported(pin->valueint, cJSON_IsTrue(up), cJSON_IsTrue(down))))
        goto invalid;
    return ESP_OK;
invalid:
    cJSON_Delete(*params);
    *params = NULL;
    error->code = "INVALID_PARAMS";
    error->message = "invalid ESP8266 pin, pull, level or parameters";
    return ESP_ERR_INVALID_ARG;
}
