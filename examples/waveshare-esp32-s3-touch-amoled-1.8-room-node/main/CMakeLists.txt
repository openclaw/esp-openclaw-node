# LVGL calls the allocator from a later archive; retain its otherwise unreferenced object.
idf_component_register(
    WHOLE_ARCHIVE
    SRCS
        "main.c"
        "../../common/waveshare_room.c"
        "watch_lvgl_allocator.c"
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "../../common"
    REQUIRES
        esp-openclaw-room-node
        esp_driver_gpio
        esp_timer
        espressif__esp_codec_dev
        espressif__esp_lcd_touch
        espressif__esp_lvgl_port
        freertos
        lvgl__lvgl
        waveshare__esp32_s3_touch_amoled_1_8)
