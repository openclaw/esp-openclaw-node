/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include "esp_openclaw_room_node.h"
#include "bsp/esp-bsp.h"
#include "esp_codec_dev_defaults.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

typedef struct {
    i2c_master_bus_handle_t i2c;
    const audio_codec_data_if_t *data;
    const audio_codec_if_t *speaker;
} waveshare_audio_t;

esp_err_t waveshare_start_boot_task(TaskFunction_t task);
void waveshare_align_flush(lv_event_t *event);
bool waveshare_display_lock(void *ctx, uint32_t timeout_ms);
void waveshare_display_unlock(void *ctx);
esp_err_t waveshare_set_brightness(void *ctx, int percent);
esp_err_t waveshare_start_playback(esp_openclaw_room_audio_handles_t *handles,
                                   waveshare_audio_t *audio, unsigned rate_hz, bool duplex);
