// SPDX-License-Identifier: Apache-2.0
#include <stdlib.h>
#include <string.h>
#include "mbedtls/base64.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "link.h"
#include "trust.h"

#define PIN_KEY "lx106_tls_v1"
static char endpoint[sizeof(((oc_anchor_t *)0)->uri)];

const char *oc_trusted_uri(void)
{
    return endpoint[0] ? endpoint : NULL;
}

static bool valid(const oc_anchor_t *a)
{
    oc_endpoint_t dst;
    if (!a->length || a->length > sizeof(a->der) ||
        !memchr(a->uri, 0, sizeof(a->uri)) || !oc_endpoint(a->uri, &dst) ||
        !memchr(a->name, 0, sizeof(a->name))) return false;

    mbedtls_x509_crt crt;
    mbedtls_x509_crt_init(&crt);
    uint32_t flags = 0;
    const char *name = a->name[0] ? a->name : dst.host;
    bool ok = !mbedtls_x509_crt_parse_der_nocopy(&crt, a->der, a->length) &&
              crt.raw.len == a->length &&
              !mbedtls_x509_crt_verify(&crt, &crt, NULL, name, &flags, NULL, NULL) &&
              !flags;
    mbedtls_x509_crt_free(&crt);
    return ok;
}

esp_err_t oc_anchor_load(oc_anchor_t *a)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open("openclaw", NVS_READONLY, &h);
    if (err == ESP_OK) {
        size_t size = sizeof(*a);
        err = nvs_get_blob(h, PIN_KEY, a, &size);
        nvs_close(h);
        if (err == ESP_OK) {
            if (size != sizeof(*a) || !valid(a)) return ESP_ERR_INVALID_ARG;
            memcpy(endpoint, a->uri, sizeof(endpoint));
        }
    }
    return err;
}

bool oc_anchor_store(const char *uri, const char *encoded, const char *name)
{
    if (strlen(uri) >= sizeof(endpoint)) return false;
    if (name && (!*name || strlen(name) >= sizeof(((oc_anchor_t *)0)->name) ||
                 strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789.-")
                    != strlen(name))) return false;
    oc_anchor_t *a = calloc(1, sizeof(*a));
    if (!a) return false;
    strcpy(a->uri, uri);
    if (name) strcpy(a->name, name);
    size_t size = 0;
    bool ok = false;
    if (!mbedtls_base64_decode(a->der, sizeof(a->der), &size,
                               (const uint8_t *)encoded, strlen(encoded))) {
        a->length = (uint16_t)size;
        nvs_handle_t h;
        if (valid(a) && nvs_open("openclaw", NVS_READWRITE, &h) == ESP_OK) {
            ok = nvs_set_blob(h, PIN_KEY, a, sizeof(*a)) == ESP_OK && nvs_commit(h) == ESP_OK;
            nvs_close(h);
        }
    }
    // A running client and its retry worker always see the same immutable
    // endpoint/certificate pair. New trust takes effect only at next boot.
    free(a);
    return ok;
}
