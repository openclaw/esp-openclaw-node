// SPDX-License-Identifier: Apache-2.0
// The only network endpoint is a synthetic fixture on loopback.
#include "mock.h"
#include "esp_openclaw_node_wifi.h"
#include "pins.h"
#undef inet_pton
#define SIMULATED_SUBNET "10.23.0."
int test_loopback(int af, const char *where, void *dst)
{
    assert(af == AF_INET && !strcmp(where, SIMULATED_SUBNET "1"));
    return inet_pton(af, "127.0.0.1", dst);
}
struct sync {
    pthread_mutex_t lock;
    pthread_cond_t cond;
    size_t n, capacity, sz;
    unsigned bits;
    unsigned char buf[];
};
struct task {
    void (*fn)(void *);
    void *arg;
    struct sync *signal;
};
static _Thread_local TaskHandle_t self;
static int wait_on(struct sync *s, unsigned ms)
{
    if (!ms)
        return ETIMEDOUT;
    if (ms == portMAX_DELAY)
        return pthread_cond_wait(&s->cond, &s->lock);
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    t.tv_sec += ms / 1000;
    t.tv_nsec += (ms % 1000) * 1000000;
    t.tv_sec += t.tv_nsec / 1000000000;
    t.tv_nsec %= 1000000000;
    return pthread_cond_timedwait(&s->cond, &s->lock, &t);
}
QueueHandle_t xQueueCreate(size_t cap, size_t sz)
{
    struct sync *s = calloc(1, sizeof(*s) + cap * sz);
    assert(s);
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&s->lock, &a);
    pthread_mutexattr_destroy(&a);
    pthread_cond_init(&s->cond, 0);
    s->capacity = cap;
    s->sz = sz;
    return s;
}
void vQueueDelete(struct sync *s)
{
    pthread_cond_destroy(&s->cond);
    pthread_mutex_destroy(&s->lock);
    free(s);
}
int xQueueReceive(struct sync *s, void *buf, TickType_t ms)
{
    pthread_mutex_lock(&s->lock);
    while (!s->n && !wait_on(s, ms)) {
    }
    int ok = s->n > 0;
    if (ok) {
        if (s->sz)
            memcpy(buf, s->buf, s->sz);
        --s->n;
        if (s->n && s->sz)
            memmove(s->buf, s->buf + s->sz, s->n * s->sz);
        pthread_cond_broadcast(&s->cond);
    }
    pthread_mutex_unlock(&s->lock);
    return ok;
}
int xQueueSend(struct sync *s, const void *buf, TickType_t ms)
{
    pthread_mutex_lock(&s->lock);
    while (s->n == s->capacity && !wait_on(s, ms)) {
    }
    int ok = s->n < s->capacity;
    if (ok) {
        if (s->sz)
            memcpy(s->buf + s->n * s->sz, buf, s->sz);
        ++s->n;
        pthread_cond_broadcast(&s->cond);
    }
    pthread_mutex_unlock(&s->lock);
    return ok;
}
SemaphoreHandle_t sem_create(unsigned n)
{
    struct sync *s = xQueueCreate(1, 0);
    s->n = n;
    return s;
}
int xSemaphoreTakeRecursive(struct sync *s, TickType_t ticks) { return !pthread_mutex_lock(&s->lock); }
int xSemaphoreGiveRecursive(struct sync *s) { return !pthread_mutex_unlock(&s->lock); }
int xSemaphoreTake(struct sync *s, TickType_t ticks) { return xQueueReceive(s, NULL, ticks); }
int xSemaphoreGive(struct sync *s) { return xQueueSend(s, NULL, 0); }
EventBits_t xEventGroupGetBits(struct sync *s) { return xEventGroupSetBits(s, 0); }
EventBits_t xEventGroupSetBits(struct sync *s, EventBits_t mask)
{
    pthread_mutex_lock(&s->lock);
    unsigned val = (s->bits |= mask);
    if (mask)
        pthread_cond_broadcast(&s->cond);
    pthread_mutex_unlock(&s->lock);
    return val;
}
EventBits_t xEventGroupClearBits(struct sync *s, EventBits_t mask)
{
    pthread_mutex_lock(&s->lock);
    unsigned val = s->bits;
    s->bits &= ~mask;
    pthread_mutex_unlock(&s->lock);
    return val;
}
EventBits_t xEventGroupWaitBits(struct sync *s, EventBits_t mask, int clear, int all, TickType_t ms)
{
    pthread_mutex_lock(&s->lock);
    while ((all ? (s->bits & mask) != mask : !(s->bits & mask)) && !wait_on(s, ms)) {
    }
    unsigned val = s->bits;
    if (clear)
        s->bits &= ~mask;
    pthread_mutex_unlock(&s->lock);
    return val;
}
static void *launch(void *arg)
{
    self = arg;
    self->fn(self->arg);
    return NULL;
}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return self; }
BaseType_t xTaskCreate(void (*fn)(void *), const char *name, unsigned stack, void *arg,
                       unsigned priority, TaskHandle_t *out)
{
    struct task *t = calloc(1, sizeof(*t));
    assert(t);
    t->signal = sem_create(0);
    t->fn = fn;
    t->arg = arg;
    if (out)
        *out = t;
    pthread_t id;
    assert(!pthread_create(&id, NULL, launch, t));
    pthread_detach(id);
    return pdTRUE;
}
void vTaskDelete(TaskHandle_t t)
{
    assert(!t);
    vQueueDelete(self->signal);
    free(self);
    pthread_exit(NULL);
}
void vTaskDelay(TickType_t ticks) { usleep(1000 * ticks); }
unsigned ulTaskNotifyTake(int clear, TickType_t ms) { return xSemaphoreTake(self->signal, ms); }
void xTaskNotifyGive(TaskHandle_t t) { xSemaphoreGive(t->signal); }
int64_t esp_timer_get_time(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (int64_t)now.tv_sec * 1000000 + now.tv_nsec / 1000;
}
const char *esp_err_to_name(int err) { return err ? "ERROR" : "OK"; }
const esp_app_desc_t *esp_ota_get_app_description(void)
{
    static const esp_app_desc_t app = {"1.4.1-lx106.1", "esp8266-node", "Dec 31 2026", "12:00:00"};
    return &app;
}
unsigned char *SHA1(const unsigned char *, size_t, unsigned char *);
unsigned char *SHA256(const unsigned char *, size_t, unsigned char *);
int esp_sha1_update(esp_sha1_t *p, const void *buf, size_t n)
{
    assert(n <= sizeof(p->buf) - p->n);
    memcpy(p->buf + p->n, buf, n);
    p->n += n;
    return 0;
}
int esp_sha1_finish(esp_sha1_t *p, uint8_t *out) { return SHA1(p->buf, p->n, out) == NULL; }
int esp_sha256_finish(esp_sha256_t *p, uint8_t *out) { return SHA256(p->buf, p->n, out) == NULL; }
struct record {
    char key[20];
    unsigned char data[2048];
    size_t len;
};
static struct record cache[12];
int nvs_flash_init(void)
{
    FILE *f = fopen("fixture-nvs", "rb");
    if (f) {
        assert(fread(cache, sizeof cache, 1, f) == 1);
        fclose(f);
    }
    return ESP_OK;
}
int nvs_open(const char *ns, int mode, nvs_handle_t *h)
{
    assert(!strcmp(ns, "openclaw"));
    *h = 1;
    return ESP_OK;
}
void nvs_close(nvs_handle_t h) {}
int nvs_commit(nvs_handle_t h)
{
    FILE *f = fopen("fixture-nvs", "wb");
    assert(f);
    assert(fwrite(cache, sizeof cache, 1, f) == 1);
    fclose(f);
    return ESP_OK;
}
static struct record *slot(const char *k)
{
    for (size_t i = 0; i < 12; i++)
        if (!strcmp(cache[i].key, k))
            return cache + i;
    return NULL;
}
int nvs_get_blob(nvs_handle_t h, const char *k, void *p, size_t *n)
{
    struct record *r = slot(k);
    if (!r)
        return ESP_ERR_NVS_NOT_FOUND;
    if (p && *n < r->len) {
        *n = r->len;
        return ESP_ERR_NVS_INVALID_LENGTH;
    }
    if (p)
        memcpy(p, r->data, r->len);
    *n = r->len;
    return ESP_OK;
}
int nvs_set_blob(nvs_handle_t h, const char *k, const void *p, size_t n)
{
    struct record *r = slot(k);
    if (!r)
        r = slot("");
    assert(r && n <= sizeof r->data && strlen(k) < sizeof r->key);
    strcpy(r->key, k);
    memcpy(r->data, p, n);
    r->len = n;
    return ESP_OK;
}
int nvs_get_u8(nvs_handle_t h, const char *k, uint8_t *p)
{
    size_t n = 1;
    return nvs_get_blob(h, k, p, &n);
}
int nvs_set_u8(nvs_handle_t h, const char *k, uint8_t v) { return nvs_set_blob(h, k, &v, 1); }
int nvs_erase_key(nvs_handle_t h, const char *k)
{
    struct record *r = slot(k);
    if (!r)
        return ESP_ERR_NVS_NOT_FOUND;
    memset(r, 0, sizeof *r);
    return ESP_OK;
}
static unsigned levels;
int gpio_get_level(int pin)
{
    assert(oc_gpio_allowed(pin));
    return (levels >> pin) & 1;
}
int gpio_set_level(int pin, int value)
{
    assert(oc_gpio_allowed(pin) && (value == 0 || value == 1));
    levels = (levels & ~(1u << pin)) | ((unsigned)value << pin);
    return ESP_OK;
}
int gpio_config(const gpio_config_t *cfg)
{
    assert(oc_gpio_allowed(__builtin_ctz(cfg->pin_bit_mask)));
    return ESP_OK;
}
void esp_openclaw_node_wifi_get_status(esp_openclaw_node_wifi_status_t *status)
{
    *status = (esp_openclaw_node_wifi_status_t){.connected = true,
                                                .ap_info_valid = true,
                                                .has_saved_network = true,
                                                .ssid = "simulated",
                                                .ip = SIMULATED_SUBNET "2",
                                                .rssi = -55,
                                                .channel = 1,
                                                .authmode = WIFI_AUTH_WPA2_PSK};
}
bool esp_openclaw_node_wifi_is_connected(void) { return true; }
bool esp_openclaw_node_wifi_wait_for_connection(TickType_t t) { return true; }
int esp_openclaw_node_wifi_start(void) { return ESP_OK; }
int esp_openclaw_node_wifi_set_credentials(const char *a, const char *b)
{
    return ESP_ERR_NOT_SUPPORTED;
}
int esp_openclaw_node_wifi_scan(wifi_ap_record_t *a, uint16_t *b, uint16_t *c)
{
    return ESP_ERR_NOT_SUPPORTED;
}
int esp_openclaw_node_wifi_connect(void) { return ESP_OK; }
int esp_openclaw_node_wifi_disconnect(void) { return ESP_ERR_NOT_SUPPORTED; }
int esp_openclaw_node_wifi_clear_credentials(void) { return ESP_ERR_NOT_SUPPORTED; }
void app_main(void);
int main(void)
{
    app_main();
    return 0;
}
