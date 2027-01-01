// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "esp_err.h"
#include "esp_log.h"
#define ESP_RETURN_ON_ERROR(expr, tag, fmt, ...) do {            \
    esp_err_t status_ = (expr);                                  \
    if (status_ != ESP_OK) {                                     \
        ESP_LOGE(tag, fmt, ##__VA_ARGS__);                       \
        return status_;                                           \
    }                                                             \
} while (0)
