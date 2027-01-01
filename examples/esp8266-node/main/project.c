// SPDX-License-Identifier: Apache-2.0
// Bounded streaming equivalent of the stock handshake parser's field selection.
// Keep the actual JSON tokens the node consumes. Discarded containers
// still pass through the byte, depth, grammar, escape and UTF-8 checks.
#include <string.h>
#include "cJSON.h"
#include "internal/esp_openclaw_utf8.h"
#include "project.h"

enum phase { OBJECT_FIRST, KEY, COLON, VALUE, OBJECT_END, ARRAY_FIRST, ITEM, ARRAY_END };
enum string_state { NONE, STRING, ESCAPE, HEX1, HEX2, HEX3, HEX4, LOW_SLASH, LOW_U };
enum number_state { NOT_NUMERIC, MINUS, ZERO, INTEGER, DOT, FRACTION, EXP, SIGN, POWER };

void oc_project_clear(oc_project_t *j)
{
    memset(j, 0, sizeof(*j));
}

// Payload can come before the event name. On overflow retain the envelope,
// continue validating the entire JSON grammar, and commit to accepting ONLY
// a health event. This projection must never reach a command or login parser.
static bool compact_health(oc_project_t *j)
{
    if (!j->payload_start || j->health_only) return false;
    j->health_only = true;
    j->tokens -= j->payload_tokens;
    if (j->payload) {
        j->length = j->payload_start;
        j->skip = 2;
    } else {
        // Overflow while reading fields after the payload, e.g. seq.
        size_t extra = j->payload_end - j->payload_start;
        memmove(j->text + j->payload_start, j->text + j->payload_end,
                j->length - j->payload_end);
        j->length -= extra;
        if (j->key_start >= j->payload_end) j->key_start -= extra;
    }
    return true;
}

static bool put(oc_project_t *j, unsigned char c)
{
    if (!j->skip && j->length >= OC_TEXT_LIMIT && !compact_health(j)) return false;
    if (j->skip) return true;
    if (j->length >= OC_TEXT_LIMIT) return false;
    j->text[j->length++] = (char)c;
    return true;
}

static bool key_is(oc_project_t *j, const char *s)
{
    size_t n = j->length - j->key_start - 1;
    return strlen(s) == n && !memcmp(s, j->text + j->key_start, n);
}

static bool string_byte(oc_project_t *j, uint8_t c)
{
    if (c < 0x20 || !put(j, c)) return false;
    if (j->utf_need) {
        if ((c & 0xc0) != 0x80) return false;
        j->utf[j->utf_count++] = (char)c;
        return --j->utf_need || esp_openclaw_utf8_valid(j->utf, j->utf_count);
    }
    switch (j->string_state) {
    case STRING:
        if (c == '\\') j->string_state = ESCAPE;
        else if (c == '"') {
            j->string_state = NONE;
            if (j->key) {
                j->stack[j->depth - 1] = COLON;
                j->key = false;
                if (!j->skip) {
                    j->payload_next = j->depth == 1 && key_is(j, "payload");
                    j->discard_next = j->depth == 2 && j->payload &&
                        (key_is(j, "features") || key_is(j, "snapshot") ||
                         key_is(j, "server") || key_is(j, "policy") ||
                         key_is(j, "pluginSurfaceUrls") || key_is(j, "controlUiTabs") ||
                         key_is(j, "controlUiWidgetKinds") || key_is(j, "controlUiLinkReaders"));
                }
            }
        } else if (c >= 0x80) {
            if (c < 0xc2 || c > 0xf4) return false;
            j->utf[0] = (char)c;
            j->utf_count = 1;
            j->utf_need = c < 0xe0 ? 1 : c < 0xf0 ? 2 : 3;
        }
        return true;
    case ESCAPE:
        if (c == 'u') {
            j->unicode = 0;
            j->string_state = HEX1;
            return true;
        }
        j->string_state = STRING;
        return strchr("\"\\/bfnrt", c) != NULL;
    case LOW_SLASH:
        j->string_state = LOW_U;
        return c == '\\';
    case LOW_U:
        j->unicode = 0;
        j->string_state = HEX1;
        return c == 'u';
    default:
        if (c >= '0' && c <= '9') j->unicode = 16 * j->unicode + c - '0';
        else if (c >= 'a' && c <= 'f') j->unicode = 16 * j->unicode + c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') j->unicode = 16 * j->unicode + c - 'A' + 10;
        else return false;
        if (j->string_state++ < HEX4) return true;
        j->string_state = STRING;
        if (!j->unicode) return false;
        if (j->high) {
            j->high = 0;
            return j->unicode >= 0xdc00 && j->unicode <= 0xdfff;
        }
        if (j->unicode >= 0xd800 && j->unicode <= 0xdbff) {
            j->high = 1;
            j->string_state = LOW_SLASH;
            return true;
        }
        return j->unicode < 0xdc00 || j->unicode > 0xdfff;
    }
}

static bool number_byte(oc_project_t *j, uint8_t c)
{
    unsigned state = j->number;
    if (c >= '0' && c <= '9') {
        if (state == ZERO) return false;
        if (state == MINUS) j->number = c == '0' ? ZERO : INTEGER;
        if (state == DOT) j->number = FRACTION;
        if (state == SIGN || state == EXP) j->number = POWER;
    } else if (c == '.' && (state == INTEGER || state == ZERO)) {
        j->number = DOT;
    } else if ((c == 'e' || c == 'E') && (state == INTEGER || state == ZERO || state == FRACTION)) {
        j->number = EXP;
    } else if ((c == '-' || c == '+') && state == EXP) {
        j->number = SIGN;
    } else {
        j->number = NOT_NUMERIC;
        return state == INTEGER || state == ZERO || state == POWER || state == FRACTION;
    }
    return put(j, c);
}

static bool feed_byte(oc_project_t *j, uint8_t c)
{
    if (j->string_state) return string_byte(j, c);
    if (j->literal) {
        if ((unsigned char)*j->literal++ != c) return false;
        if (!*j->literal) j->literal = NULL;
        return put(j, c);
    }
    if (j->number) {
        if (!number_byte(j, c)) return false;
        if (j->number) return true;
    }
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') return true;
    if (j->done) return false;
    if (!j->depth) {
        j->stack[j->depth++] = OBJECT_FIRST;
        return c == '{' && put(j, c);
    }
    uint8_t *phase = &j->stack[j->depth - 1];
    if (c == '}' || c == ']') {
        bool close = c == '}' ? *phase == OBJECT_FIRST || *phase == OBJECT_END
                              : *phase == ARRAY_FIRST || *phase == ARRAY_END;
        if (!close) return false;
        if (j->depth == j->skip) j->skip = 0;
        if (j->depth == 2 && j->payload) {
            j->payload_end = j->length;
            j->payload = false;
        }
        if (!--j->depth) j->done = true;
        return put(j, c);
    }
    if (*phase == OBJECT_END || *phase == ARRAY_END) {
        *phase = *phase == OBJECT_END ? KEY : ITEM;
        return c == ',' && put(j, c);
    }
    if (*phase == COLON) {
        *phase = VALUE;
        return c == ':' && put(j, c);
    }
    if (*phase == OBJECT_FIRST || *phase == KEY) {
        j->key = true;
        j->key_start = j->length + 1;
        j->string_state = STRING;
        return c == '"' && put(j, c);
    }
    // Bound cJSON allocations, not only input bytes. Empty-looking arrays of
    // thousands of scalars can cost more than all the free memory on an LX106.
    bool container = c == '{' || c == '[';
    if (!j->skip && (j->tokens >= 96 || (container && j->depth >= 10))) {
        if (!compact_health(j)) return false;
    }
    if (!j->skip) {
        if (++j->tokens > 96) return false;
        if (j->payload) ++j->payload_tokens;
    }
    *phase = *phase == VALUE ? OBJECT_END : ARRAY_END;
    bool omit = j->discard_next;
    bool payload = j->payload_next;
    j->discard_next = j->payload_next = false;
    if (!put(j, c)) return false;
    if (container) {
        if (j->depth >= OC_DEPTH || (!j->skip && j->depth >= 10)) return false;
        j->stack[j->depth++] = c == '{' ? OBJECT_FIRST : ARRAY_FIRST;
        if (payload && c == '{') {
            if (j->payload_start) return false;
            j->payload_start = j->length;
            j->payload = true;
        }
        if (omit && !j->skip) {
            j->skip = j->depth;
            j->reduced = true;
        }
    } else if (c == '"') j->string_state = STRING;
    else if (c == 't') j->literal = "rue";
    else if (c == 'f') j->literal = "alse";
    else if (c == 'n') j->literal = "ull";
    else if (c == '-') j->number = MINUS;
    else if (c >= '0' && c <= '9') j->number = c == '0' ? ZERO : INTEGER;
    else return false;
    return true;
}

bool oc_project_feed(oc_project_t *j, const uint8_t *data, size_t len)
{
    if (len > OC_WIRE_LIMIT - j->total) return false;
    j->total += len;
    for (size_t i = 0; i < len; ++i)
        if (!feed_byte(j, data[i])) return false;
    return true;
}

static const cJSON *field(const cJSON *object, const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(object, key);
}

static bool equals(const cJSON *v, const char *s)
{
    return cJSON_IsString(v) && !strcmp(v->valuestring, s);
}

static bool unique(const cJSON *object)
{
    if (!cJSON_IsObject(object)) return false;
    for (const cJSON *a = object->child; a; a = a->next)
        for (const cJSON *b = a->next; b; b = b->next)
            if (!strcmp(a->string, b->string)) return false;
    return true;
}

bool oc_project_finish(oc_project_t *j)
{
    if (!j->done || j->skip || j->depth || j->string_state || j->number || j->literal) return false;
    j->text[j->length] = 0;
    cJSON *root = cJSON_ParseWithLength(j->text, j->length);
    if (!root) return false;
    const cJSON *payload = field(root, "payload");
    bool valid = unique(root);
    if (j->health_only || equals(field(root, "event"), "health")) {
        j->ignore = valid && equals(field(root, "type"), "event") &&
                    equals(field(root, "event"), "health") && cJSON_IsObject(payload);
        cJSON_Delete(root);
        return j->ignore;
    }
    const cJSON *auth = field(payload, "auth");
    const cJSON *scopes = field(auth, "scopes");
    const cJSON *extra = field(auth, "deviceTokens");
    bool hello = equals(field(payload, "type"), "hello-ok");
    // Only a hello can be forwarded after projection. Require a node-only token
    // before the stock role-aware session store sees the response.
    // Check every hello. Only the stock worker knows whether the id matches
    // an outstanding request; an unrelated response cannot disable this check.
    valid = valid && (!j->reduced || hello);
    if (hello) {
        const cJSON *token = field(auth, "deviceToken");
        valid = valid && unique(payload) && unique(auth) &&
                equals(field(root, "type"), "res") && cJSON_IsTrue(field(root, "ok")) &&
                cJSON_IsString(field(root, "id")) && equals(field(auth, "role"), "node") &&
                cJSON_IsString(token) && token->valuestring[0] &&
                (!scopes || (cJSON_IsArray(scopes) && !scopes->child)) &&
                (!extra || (cJSON_IsArray(extra) && !extra->child));
    }
    cJSON_Delete(root);
    return valid;
}
