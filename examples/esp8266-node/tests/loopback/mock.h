// SPDX-License-Identifier: Apache-2.0
#pragma once
#include <assert.h>
#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/select.h>
#include <sys/random.h>
#include "sdkconfig.h"
typedef int esp_err_t;
enum {
    ESP_OK,
    ESP_FAIL = -1,
    ESP_ERR_INVALID_ARG = 100,
    ESP_ERR_INVALID_STATE,
    ESP_ERR_NOT_FOUND,
    ESP_ERR_NO_MEM,
    ESP_ERR_NVS_INVALID_LENGTH,
    ESP_ERR_NVS_NOT_FOUND,
    ESP_ERR_TIMEOUT,
    ESP_ERR_INVALID_SIZE,
    ESP_ERR_NOT_SUPPORTED,
    ESP_ERR_WIFI_STATE
};
const char *esp_err_to_name(int err);
#define ESP_ERROR_CHECK(x) assert((x) == ESP_OK)
#define LOG(tag, fmt, ...)                                                                             \
    do {                                                                                               \
        if (getenv("SIM_VERBOSE"))                                                                     \
            fprintf(stderr, "%s: " fmt "\n", tag, ##__VA_ARGS__);                                      \
    } while (0)
#define ESP_LOGI LOG
#define ESP_LOGD LOG
#define ESP_LOGW LOG
#define ESP_LOGE LOG
#define BIT0 1
#define BIT1 2
#define BIT2 4
typedef struct sync *SemaphoreHandle_t, *QueueHandle_t, *EventGroupHandle_t;
typedef struct task *TaskHandle_t;
typedef unsigned TickType_t, EventBits_t;
typedef int BaseType_t;
typedef const char *esp_event_base_t;
typedef void (*esp_event_handler_t)(void *, esp_event_base_t, int32_t, void *);
typedef enum {
    WS_TRANSPORT_OPCODES_CONT = 0,
    WS_TRANSPORT_OPCODES_TEXT = 1,
    WS_TRANSPORT_OPCODES_BINARY = 2,
    WS_TRANSPORT_OPCODES_CLOSE = 8,
    WS_TRANSPORT_OPCODES_PING = 9,
    WS_TRANSPORT_OPCODES_PONG = 10
} ws_transport_opcodes_t;
#define pdMS_TO_TICKS(x) (x)
#define pdPASS 1
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
BaseType_t xTaskCreate(void (*)(void *), const char *, unsigned, void *, unsigned, TaskHandle_t *);
TaskHandle_t xTaskGetCurrentTaskHandle(void);
void vTaskDelete(TaskHandle_t);
void vTaskDelay(TickType_t);
unsigned ulTaskNotifyTake(int, TickType_t);
void xTaskNotifyGive(TaskHandle_t);
QueueHandle_t xQueueCreate(size_t, size_t);
int xQueueReceive(QueueHandle_t, void *, TickType_t);
int xQueueSend(QueueHandle_t, const void *, TickType_t);
void vQueueDelete(QueueHandle_t);
SemaphoreHandle_t sem_create(unsigned);
int xSemaphoreTakeRecursive(SemaphoreHandle_t, TickType_t);
int xSemaphoreGiveRecursive(SemaphoreHandle_t);
int xSemaphoreTake(SemaphoreHandle_t, TickType_t);
int xSemaphoreGive(SemaphoreHandle_t);
#define xSemaphoreCreateRecursiveMutex() sem_create(0)
#define xSemaphoreCreateBinary() sem_create(0)
#define xSemaphoreCreateMutex() sem_create(1)
#define vSemaphoreDelete vQueueDelete
#define vEventGroupDelete vQueueDelete
#define xEventGroupCreate() sem_create(0)
EventBits_t xEventGroupGetBits(EventGroupHandle_t);
EventBits_t xEventGroupClearBits(EventGroupHandle_t, EventBits_t);
EventBits_t xEventGroupSetBits(EventGroupHandle_t, EventBits_t);
EventBits_t xEventGroupWaitBits(EventGroupHandle_t, EventBits_t, int, int, TickType_t);
size_t strlcpy(char *, const char *, size_t);
size_t strlcat(char *, const char *, size_t);
int64_t esp_timer_get_time(void);
#define MALLOC_CAP_INTERNAL 0
#define MALLOC_CAP_8BIT 0
#define heap_caps_get_free_size(caps) ((void)(caps), 30000)
#define esp_get_free_heap_size() 30000
#define esp_get_minimum_free_heap_size() 11000
#define esp_get_idf_version() "test-rtos"
#define esp_reset_reason() 1
#define esp_restart() _Exit(0)
typedef struct {
    const char *version;
    const char *project_name, *date, *time;
} esp_app_desc_t;
const esp_app_desc_t *esp_ota_get_app_description(void);
#define esp_fill_random(p, n) assert(getrandom((p), (n), 0) == (ssize_t)(n))
typedef struct {
    uint8_t buf[128];
    size_t n;
} esp_sha1_t, esp_sha256_t;
#define esp_sha1_init(c) ((c)->n = 0, 0)
#define esp_sha256_init esp_sha1_init
int esp_sha1_update(esp_sha1_t *, const void *, size_t);
#define esp_sha256_update esp_sha1_update
int esp_sha1_finish(esp_sha1_t *, uint8_t *);
int esp_sha256_finish(esp_sha256_t *, uint8_t *);
int mbedtls_base64_encode(unsigned char *, size_t, size_t *, const unsigned char *, size_t);
int mbedtls_base64_decode(unsigned char *, size_t, size_t *, const unsigned char *, size_t);
int sodium_init(void);
void sodium_memzero(void *, size_t);
int crypto_sign_seed_keypair(unsigned char *, unsigned char *, const unsigned char *);
int crypto_sign_detached(unsigned char *, unsigned long long *, const unsigned char *,
                         unsigned long long, const unsigned char *);
enum { NVS_READONLY, NVS_READWRITE };
typedef int nvs_handle_t;
int nvs_flash_init(void);
int nvs_open(const char *, int, nvs_handle_t *);
int nvs_erase_key(nvs_handle_t, const char *);
void nvs_close(nvs_handle_t);
int nvs_commit(nvs_handle_t);
int nvs_get_blob(nvs_handle_t, const char *, void *, size_t *);
int nvs_set_blob(nvs_handle_t, const char *, const void *, size_t);
int nvs_get_u8(nvs_handle_t, const char *, uint8_t *);
int nvs_set_u8(nvs_handle_t, const char *, uint8_t);
#define nvs_get_str nvs_get_blob
#define nvs_set_str(h, k, v) nvs_set_blob(h, k, v, strlen(v) + 1)
typedef int gpio_num_t, gpio_mode_t;
enum {
    GPIO_MODE_DISABLE = 0,
    GPIO_MODE_INPUT = 1,
    GPIO_MODE_OUTPUT = 2,
    GPIO_PULLUP_DISABLE = 0,
    GPIO_PULLUP_ENABLE = 1,
    GPIO_PULLDOWN_ENABLE = 1,
    GPIO_PULLDOWN_DISABLE = 0,
    GPIO_INTR_DISABLE = 0,
    GPIO_MODE_DEF_INPUT = 1,
    GPIO_MODE_DEF_OUTPUT = 2,
    GPIO_NUM_MAX = 17,
    ADC_READ_TOUT_MODE = 0
};
typedef struct {
    uint32_t pin_bit_mask;
    int mode, pull_up_en, pull_down_en, intr_type;
} gpio_config_t;
int gpio_set_level(int, int);
int gpio_get_level(int);
int gpio_config(const gpio_config_t *);
typedef struct {
    int mode, clk_div;
} adc_config_t;
#define adc_init(c) ((c)->mode == ADC_READ_TOUT_MODE ? ESP_OK : ESP_FAIL)
#define adc_read(v) (*(v) = 518, ESP_OK)
typedef struct {
    unsigned char ssid[33];
    int primary, rssi, authmode;
} wifi_ap_record_t;
typedef int wifi_auth_mode_t;
enum {
    WIFI_AUTH_OPEN,
    WIFI_AUTH_WEP,
    WIFI_AUTH_WPA_PSK,
    WIFI_AUTH_WPA2_PSK,
    WIFI_AUTH_WPA_WPA2_PSK,
    WIFI_AUTH_WPA2_ENTERPRISE,
    WIFI_AUTH_WPA3_PSK,
    WIFI_AUTH_WPA2_WPA3_PSK,
    WIFI_AUTH_WAPI_PSK
};
typedef struct {
    const char *command, *help, *hint;
    int (*func)(int, char **);
    void *argtable;
} esp_console_cmd_t;
int esp_console_cmd_register(const esp_console_cmd_t *);
size_t esp_console_split_argv(char *, char **, size_t);
#define uart_driver_install(...) ESP_OK
#define uart_read_bytes(u, p, n, t) (read(STDIN_FILENO, p, n) == 1 ? 1 : (_Exit(0), -1))
int test_loopback(int, const char *, void *);
#define inet_pton test_loopback
#define crypto_sign_SEEDBYTES 32U
#define crypto_sign_PUBLICKEYBYTES 32U
#define crypto_sign_SECRETKEYBYTES 64U
#define crypto_sign_BYTES 64U
