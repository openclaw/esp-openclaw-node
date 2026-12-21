#include "waveshare_room.h"
#include "esp_check.h"
#include "driver/gpio.h"
#include "esp_heap_caps.h"
#include "esp_log.h"

#define TAG "waveshare_room"
#define WAVESHARE_DRAW_ROWS 16

static void (*toggle_room_view)(void);

static void boot_button_task(void *arg)
{
    (void)arg;
    bool was_pressed = false;
    for (;;) {
        bool pressed = gpio_get_level(GPIO_NUM_0) == 0;
        if (pressed && !was_pressed && toggle_room_view != NULL) {
            toggle_room_view();
        }
        was_pressed = pressed;
        vTaskDelay(pdMS_TO_TICKS(60));
    }
}

static esp_err_t waveshare_setup_local_input(void *ctx, void (*toggle_view)(void))
{
    (void)ctx;
    toggle_room_view = toggle_view;
    return waveshare_start_boot_task(boot_button_task);
}

static lv_display_t *waveshare_display_start(void *ctx)
{
    (void)ctx;
    lv_display_t *display = bsp_display_start();
    if (display == NULL || !bsp_display_lock(0)) {
        return NULL;
    }

    /* SH8601 QSPI cannot DMA from PSRAM. Allocate the two partial buffers once
     * from internal DMA memory, and keep invalidations on even full-width rows. */
    size_t draw_bytes = (size_t)BSP_LCD_H_RES * WAVESHARE_DRAW_ROWS * sizeof(uint16_t);
    void *draw_a = heap_caps_aligned_alloc(
        CONFIG_LV_DRAW_BUF_ALIGN, draw_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *draw_b = heap_caps_aligned_alloc(
        CONFIG_LV_DRAW_BUF_ALIGN, draw_bytes, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (draw_a == NULL || draw_b == NULL) {
        heap_caps_free(draw_a);
        heap_caps_free(draw_b);
        bsp_display_unlock();
        ESP_LOGE(TAG, "both internal DMA draw buffers are required for SH8601");
        return NULL;
    }
    lv_display_set_buffers(
        display, draw_a, draw_b, (uint32_t)draw_bytes, LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_add_event_cb(display, waveshare_align_flush, LV_EVENT_INVALIDATE_AREA, NULL);
    bsp_display_unlock();
    return display;
}

static esp_err_t waveshare_audio_open(
    void *ctx,
    esp_openclaw_room_audio_handles_t *handles)
{
    (void)ctx;
    waveshare_audio_t audio;
    esp_err_t err = waveshare_start_playback(handles, &audio, 24000, false);
    if (err != ESP_OK) return err;

    audio_codec_i2c_cfg_t microphone_ctrl_cfg = {
        .port = BSP_I2C_NUM,
        .addr = ES7210_CODEC_DEFAULT_ADDR,
        .bus_handle = audio.i2c,
    };
    const audio_codec_ctrl_if_t *microphone_ctrl =
        audio_codec_new_i2c_ctrl(&microphone_ctrl_cfg);
    ESP_RETURN_ON_FALSE(
        microphone_ctrl != NULL, ESP_ERR_NO_MEM, TAG, "ES7210 control interface");
    es7210_codec_cfg_t microphone_cfg = {
        .ctrl_if = microphone_ctrl,
        /* Tested board geometry: near-end MIC1 plus speaker reference on MIC3. */
        .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC3,
    };
    const audio_codec_if_t *microphone = es7210_codec_new(&microphone_cfg);
    ESP_RETURN_ON_FALSE(
        microphone != NULL, ESP_ERR_NO_MEM, TAG, "ES7210 codec interface");
    esp_codec_dev_cfg_t microphone_dev = {
        .dev_type = ESP_CODEC_DEV_TYPE_IN,
        .codec_if = microphone,
        .data_if = audio.data,
    };
    handles->record = esp_codec_dev_new(&microphone_dev);
    ESP_RETURN_ON_FALSE(
        handles->record != NULL, ESP_ERR_NO_MEM, TAG, "ES7210 capture device");
    return ESP_OK;
}

void app_main(void)
{
    const esp_openclaw_room_node_config_t config = {
        .display_name = "OpenClaw AMOLED Room Node",
        .model_identifier = "waveshare-esp32-s3-touch-amoled-2.06",
        .display = {
            .start = waveshare_display_start,
            .setup_local_input = waveshare_setup_local_input,
            .lock = waveshare_display_lock,
            .unlock = waveshare_display_unlock,
            .set_brightness = waveshare_set_brightness,
            .native_width = BSP_LCD_H_RES,
            .native_height = BSP_LCD_V_RES,
            .safe_inset = 32,
            .animated_face = true,
            .animation_frame_ms = 16,
        },
        .audio = {
            .open = waveshare_audio_open,
            .afe_layout = "MR",
            .record_channels = 2,
            .channel_mask = 0x3,
            .playback_volume = 100,
            .playback_gain_db = 6.0f,
            .configure_input_gain = true,
            .input_gain_db = 30.0f,
        },
    };
    ESP_ERROR_CHECK(esp_openclaw_room_node_start(&config));
}
