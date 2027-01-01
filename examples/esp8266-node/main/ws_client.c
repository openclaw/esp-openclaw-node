// SPDX-License-Identifier: Apache-2.0
// Pinned WSS for the ESP8266 RTOS SDK. The shared node owns the signed
// protocol, RPCs, connection epochs and retry policy.
#include "esp_websocket_client.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mbedtls/sha1.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "mbedtls/ssl.h"
#include "link.h"
#include "trust.h"

#define STOP BIT0
#define READY BIT1
#define DONE BIT2
#define POLL_MS 200

struct oc_ws {
    oc_endpoint_t endpoint;
    esp_event_handler_t event;
    void *user;
    EventGroupHandle_t flags;
    SemaphoreHandle_t tx;
    oc_link_t *link;
    int fd;
    int stack, priority, ping_s, pong_s;
    mbedtls_ssl_context tls;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt pin;
    const char *expected_name;
    bool started, matched;
    int64_t last_pong;
};

static bool stopped(struct oc_ws *c)
{
    return (xEventGroupGetBits(c->flags) & STOP) != 0;
}

static int wait_socket(struct oc_ws *c, bool writable, int milliseconds)
{
    fd_set set;
    FD_ZERO(&set);
    FD_SET(c->fd, &set);
    struct timeval timeout = { .tv_sec = milliseconds / 1000,
                               .tv_usec = (milliseconds % 1000) * 1000 };
    return select(c->fd + 1, writable ? NULL : &set, writable ? &set : NULL, NULL, &timeout);
}

static bool dial(struct oc_ws *c)
{
    struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(c->endpoint.port) };
    if (inet_pton(AF_INET, c->endpoint.host, &addr.sin_addr) != 1) return false;
    c->fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c->fd < 0 || fcntl(c->fd, F_SETFL, O_NONBLOCK) < 0) return false;
    int rc = connect(c->fd, (struct sockaddr *)&addr, sizeof(addr));
    if (rc == 0) return true;
    if (errno != EINPROGRESS && errno != EWOULDBLOCK) return false;
    int64_t end = esp_timer_get_time() + 5000000;
    while (!stopped(c) && esp_timer_get_time() < end) {
        rc = wait_socket(c, true, POLL_MS);
        if (rc < 0) return false;
        if (rc > 0) {
            int error = 0;
            socklen_t n = sizeof(error);
            return getsockopt(c->fd, SOL_SOCKET, SO_ERROR, &error, &n) == 0 && !error;
        }
    }
    return false;
}

// mbed TLS uses nonblocking BIOs. Calls on a live TLS context are serialized
// by tx, including reads. Never hold that lock waiting for input.
static int send_tls(void *user, const unsigned char *data, size_t size)
{
    struct oc_ws *c = user;
    int n = send(c->fd, data, size, 0);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    return n > 0 ? n : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int recv_tls(void *user, unsigned char *data, size_t size)
{
    struct oc_ws *c = user;
    int n = recv(c->fd, data, size, 0);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
        return MBEDTLS_ERR_SSL_WANT_READ;
    return n >= 0 ? n : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int tls_random(void *unused, unsigned char *data, size_t size)
{
    (void)unused;
    esp_fill_random(data, size);
    return 0;
}

static int verify_leaf(void *user, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    struct oc_ws *c = user;
    // Verify the exact leaf in addition to normal required X.509 checks.
    // Never clear a library error, even if the USB pin matches.
    if (depth != 0 || crt->raw.len != c->pin.raw.len ||
        memcmp(crt->raw.p, c->pin.raw.p, crt->raw.len))
        *flags |= MBEDTLS_X509_BADCERT_NOT_TRUSTED;
    else
        c->matched = true;
    if (depth == 0 && *flags)
        puts("OC Gateway certificate rejected; check the USB pin and name against "
             "the public certificate on the trusted Gateway host");
    return 0;
}

static int wait_tls(struct oc_ws *c, int result)
{
    if (result != MBEDTLS_ERR_SSL_WANT_READ && result != MBEDTLS_ERR_SSL_WANT_WRITE)
        return -1;
    return wait_socket(c, result == MBEDTLS_ERR_SSL_WANT_WRITE, POLL_MS);
}

static bool authenticate(struct oc_ws *c)
{
    static const int suites[] = { MBEDTLS_TLS1_3_AES_128_GCM_SHA256, 0 };
    static const uint16_t groups[] = { MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1, 0 };
    if (mbedtls_ssl_config_defaults(&c->conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT))
        return false;
    mbedtls_ssl_conf_min_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_max_tls_version(&c->conf, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_ciphersuites(&c->conf, suites);
    mbedtls_ssl_conf_groups(&c->conf, groups);
    mbedtls_ssl_conf_tls13_key_exchange_modes(&c->conf,
        MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL);
    mbedtls_ssl_conf_rng(&c->conf, tls_random, NULL);
    mbedtls_ssl_conf_ca_chain(&c->conf, &c->pin, NULL);
    mbedtls_ssl_conf_authmode(&c->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_verify(&c->conf, verify_leaf, c);
    if (mbedtls_ssl_setup(&c->tls, &c->conf) ||
        mbedtls_ssl_set_hostname(&c->tls, c->expected_name)) return false;
    mbedtls_ssl_set_bio(&c->tls, c, send_tls, recv_tls, NULL);
    int64_t end = esp_timer_get_time() + 8000000;
    while (!stopped(c) && esp_timer_get_time() < end) {
        int rc = mbedtls_ssl_handshake(&c->tls);
        if (!rc) {
            if (!c->matched || mbedtls_ssl_get_verify_result(&c->tls)) return false;
            puts("OC TLS 1.3 verified");
            return true;
        }
        if (wait_tls(c, rc) < 0) break;
    }
    return false;
}

static int net_read(void *user, uint8_t *dst, size_t size)
{
    struct oc_ws *c = user;
    if (stopped(c) || xSemaphoreTake(c->tx, portMAX_DELAY) != pdTRUE) return -1;
    int rc = mbedtls_ssl_read(&c->tls, dst, size);
    xSemaphoreGive(c->tx);
    if (rc > 0) return rc;
    return wait_tls(c, rc) < 0 ? -1 : 0;
}

static int net_write(void *user, const uint8_t *data, size_t size)
{
    struct oc_ws *c = user;
    size_t offset = 0;
    int64_t end = esp_timer_get_time() + 2500000;
    while (offset < size && !stopped(c) && esp_timer_get_time() < end) {
        int rc = mbedtls_ssl_write(&c->tls, data + offset, size - offset);
        if (rc > 0) offset += (size_t)rc;
        else if (wait_tls(c, rc) < 0) break;
    }
    return offset == size ? (int)offset : -1;
}

static void random_bytes(uint8_t *dst, size_t n)
{
    esp_fill_random(dst, n);
}

static bool upgrade(struct oc_ws *c)
{
    static const char guid[] = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    uint8_t nonce[16], key[25], digest[20], accept[29];
    uint8_t challenge[24 + sizeof(guid) - 1];
    size_t count;
    random_bytes(nonce, sizeof(nonce));
    if (mbedtls_base64_encode(key, sizeof(key), &count, nonce, sizeof(nonce)) || count != 24)
        return false;
    memcpy(challenge, key, count);
    memcpy(challenge + count, guid, sizeof(guid) - 1);
    if (mbedtls_sha1(challenge, sizeof(challenge), digest) ||
        mbedtls_base64_encode(accept, sizeof(accept), &count, digest, sizeof(digest)) || count != 28)
        return false;
    key[24] = accept[28] = 0;
    char *buf = malloc(1024);
    if (!buf) return false;
    int len = snprintf(buf, 1024, "GET %s HTTP/1.1\r\nHost: %s:%u\r\n"
        "Upgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\n"
        "Sec-WebSocket-Key: %s\r\n\r\n", c->endpoint.path, c->endpoint.host,
        c->endpoint.port, key);
    bool ok = false;
    if (len > 0 && len < 1024 && net_write(c, (const uint8_t *)buf, len) == len) {
        // Read exactly through CRLFCRLF: the Gateway can put the challenge
        // in the same TCP segment as HTTP 101. It must not be discarded.
        int64_t end = esp_timer_get_time() + 5000000;
        size_t n = 0;
        while (n < 1023 && esp_timer_get_time() < end) {
            int rc = net_read(c, (uint8_t *)buf + n, 1);
            if (rc < 0) break;
            if (!rc) continue;
            if (buf[n] == '\0') break;
            ++n;
            if (n >= 4 && !memcmp(buf + n - 4, "\r\n\r\n", 4)) {
                buf[n] = '\0';
                ok = oc_upgrade_valid(buf, (const char *)accept);
                break;
            }
        }
    }
    free(buf);
    return ok;
}

int esp_websocket_client_send_with_opcode(struct oc_ws *c, ws_transport_opcodes_t opcode,
                                         const uint8_t *data, int len, TickType_t timeout)
{
    if (!c || len < 0 || (!data && len) || xSemaphoreTake(c->tx, timeout) != pdTRUE) return -1;
    bool ok = (xEventGroupGetBits(c->flags) & (STOP | READY)) == READY &&
              oc_link_send(c->link, opcode, data, (size_t)len);
    if (opcode == WS_TRANSPORT_OPCODES_CLOSE) xEventGroupClearBits(c->flags, READY);
    if (!ok) xEventGroupSetBits(c->flags, STOP);
    xSemaphoreGive(c->tx);
    return ok ? len : -1;
}

int esp_websocket_client_send_text(struct oc_ws *c, const char *data, int len, TickType_t timeout)
{
    return esp_websocket_client_send_with_opcode(c, WS_TRANSPORT_OPCODES_TEXT,
                                                (const uint8_t *)data, len, timeout);
}

static bool on_control(void *user, int opcode, const uint8_t *data, size_t len)
{
    struct oc_ws *c = user;
    if (opcode == WS_TRANSPORT_OPCODES_PONG) {
        c->last_pong = esp_timer_get_time();
        return true;
    }
    if (opcode == WS_TRANSPORT_OPCODES_CLOSE)
        return esp_websocket_client_send_with_opcode(c, WS_TRANSPORT_OPCODES_CLOSE,
            data, (int)len, pdMS_TO_TICKS(1000)) >= 0;
    if (opcode == WS_TRANSPORT_OPCODES_PING)
        return esp_websocket_client_send_with_opcode(c, WS_TRANSPORT_OPCODES_PONG,
            data, (int)len, pdMS_TO_TICKS(1000)) >= 0;
    return false;
}

static bool on_message(void *user, const char *data, size_t len)
{
    struct oc_ws *c = user;
    esp_websocket_event_data_t event = {
        .data_ptr = data, .data_len = (int)len, .payload_len = (int)len,
        .op_code = WS_TRANSPORT_OPCODES_TEXT, .fin = true,
    };
    c->event(c->user, NULL, WEBSOCKET_EVENT_DATA, &event);
    return !stopped(c);
}

static void run_client(void *arg)
{
    struct oc_ws *c = arg;
    oc_link_ops_t ops = {
        .user = c, .read = net_read, .write = net_write, .random = random_bytes,
        .control = on_control, .message = on_message,
    };
    // Reserve the JSON/frame workspace only after peak TLS handshake use.
    if (dial(c) && authenticate(c) && upgrade(c) && !stopped(c))
        c->link = oc_link_new(&ops);
    bool connected = c->link != NULL && !stopped(c);
    if (connected) {
        xEventGroupSetBits(c->flags, READY);
        c->event(c->user, NULL, WEBSOCKET_EVENT_CONNECTED, NULL);
        int64_t ping = 0, partial = 0;
        c->last_pong = esp_timer_get_time();
        int64_t next = c->last_pong + c->ping_s * 1000000LL;
        while (!stopped(c) && oc_link_poll(c->link)) {
            int64_t now = esp_timer_get_time();
            if (!oc_link_partial(c->link)) partial = 0;
            else if (!partial) partial = now;
            else if (now - partial > 10000000) break;
            if (ping && c->last_pong < ping && now - ping > c->pong_s * 1000000LL) break;
            if (now >= next && c->last_pong >= ping) {
                ping = now;
                next = now + c->ping_s * 1000000LL;
                if (esp_websocket_client_send_with_opcode(c, WS_TRANSPORT_OPCODES_PING,
                        NULL, 0, pdMS_TO_TICKS(1000)) < 0) break;
            }
        }
    }
    xSemaphoreTake(c->tx, portMAX_DELAY);
    xEventGroupClearBits(c->flags, READY);
    if (c->fd >= 0) {
        if (connected && !stopped(c)) (void)mbedtls_ssl_close_notify(&c->tls);
        close(c->fd);
        c->fd = -1;
    }
    xSemaphoreGive(c->tx);
    // ERROR alone is diagnostic for the stock worker. A failed TLS handshake
    // is terminal too; don't leave setup waiting for its 12-second timeout.
    esp_websocket_event_data_t event = {0};
    if (!connected) event.error_handle.esp_tls_last_esp_err = ESP_FAIL;
    c->event(c->user, NULL, WEBSOCKET_EVENT_DISCONNECTED, &event);
    xEventGroupSetBits(c->flags, DONE);
    vTaskDelete(NULL);
}

struct oc_ws *esp_websocket_client_init(const esp_websocket_client_config_t *cfg)
{
    if (!cfg || !cfg->uri || !cfg->disable_auto_reconnect ||
        cfg->skip_cert_common_name_check ||
        !cfg->cert_pem || !cfg->cert_len || !oc_trusted_uri() ||
        strcmp(cfg->uri, oc_trusted_uri())) return NULL;
    struct oc_ws *c = calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->fd = -1;
    c->stack = cfg->task_stack;
    c->priority = cfg->task_prio;
    c->ping_s = cfg->ping_interval_sec;
    c->pong_s = cfg->pingpong_timeout_sec;
    mbedtls_ssl_init(&c->tls);
    mbedtls_ssl_config_init(&c->conf);
    mbedtls_x509_crt_init(&c->pin);
    if (!oc_endpoint(cfg->uri, &c->endpoint) ||
        mbedtls_x509_crt_parse_der_nocopy(&c->pin, (const uint8_t *)cfg->cert_pem, cfg->cert_len) ||
        c->pin.raw.len != cfg->cert_len) {
        esp_websocket_client_destroy(c);
        return NULL;
    }
    c->expected_name = cfg->cert_common_name ? cfg->cert_common_name : c->endpoint.host;
    c->flags = xEventGroupCreate();
    c->tx = xSemaphoreCreateMutex();
    if (!c->flags || !c->tx) {
        esp_websocket_client_destroy(c);
        return NULL;
    }
    return c;
}

esp_err_t esp_websocket_register_events(struct oc_ws *c, esp_websocket_event_id_t id,
                                        esp_event_handler_t handler, void *arg)
{
    if (!c || !handler || id != WEBSOCKET_EVENT_ANY) return ESP_ERR_INVALID_ARG;
    c->event = handler;
    c->user = arg;
    return ESP_OK;
}

esp_err_t esp_websocket_client_start(struct oc_ws *c)
{
    if (!c || !c->event || c->started) return ESP_ERR_INVALID_STATE;
    if (xTaskCreate(run_client, "oc_ws", c->stack, c, c->priority, NULL) != pdPASS)
        return ESP_ERR_NO_MEM;
    c->started = true;
    return ESP_OK;
}

esp_err_t esp_websocket_client_stop(struct oc_ws *c)
{
    if (!c) return ESP_ERR_INVALID_ARG;
    if (c->started) {
        xEventGroupSetBits(c->flags, STOP);
        xEventGroupWaitBits(c->flags, DONE, pdFALSE, pdTRUE, portMAX_DELAY);
        c->started = false;
    }
    return ESP_OK;
}

esp_err_t esp_websocket_client_destroy(struct oc_ws *c)
{
    if (!c) return ESP_ERR_INVALID_ARG;
    esp_websocket_client_stop(c);
    oc_link_free(c->link);
    mbedtls_ssl_free(&c->tls);
    mbedtls_ssl_config_free(&c->conf);
    mbedtls_x509_crt_free(&c->pin);
    if (c->tx) vSemaphoreDelete(c->tx);
    if (c->flags) vEventGroupDelete(c->flags);
    free(c);
    return ESP_OK;
}
