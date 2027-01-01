// SPDX-License-Identifier: Apache-2.0
#pragma once
#include_next "driver/gpio.h"
#include "pins.h"

/* The LX106 pad input register remains readable with output enabled. */
#define GPIO_MODE_INPUT_OUTPUT ((gpio_mode_t)(GPIO_MODE_DEF_INPUT | GPIO_MODE_DEF_OUTPUT))
#define GPIO_NUM_NC (-1)
#undef GPIO_IS_VALID_GPIO
#define GPIO_IS_VALID_GPIO(n) oc_gpio_allowed(n)
#define GPIO_IS_VALID_OUTPUT_GPIO(n) oc_gpio_allowed(n)

static inline esp_err_t oc_gpio_config(const gpio_config_t *config)
{
    if (!config || !config->pin_bit_mask) return ESP_ERR_INVALID_ARG;
    int pin = __builtin_ctz(config->pin_bit_mask);
    if (!oc_gpio_allowed(pin) || config->pin_bit_mask != (1u << pin) ||
        !oc_pulls_supported(pin, config->pull_up_en, config->pull_down_en)) {
        return ESP_ERR_INVALID_ARG;
    }
    return gpio_config(config);
}
#define gpio_config oc_gpio_config
