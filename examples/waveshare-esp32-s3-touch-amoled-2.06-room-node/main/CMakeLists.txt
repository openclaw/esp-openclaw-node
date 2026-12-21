idf_component_register(
    SRCS
        "main.c"
        "../../common/waveshare_room.c"
    INCLUDE_DIRS "."
    PRIV_INCLUDE_DIRS "../../common"
    REQUIRES
        esp-openclaw-room-node
        esp_driver_gpio
        espressif__esp_codec_dev
        freertos
        lvgl__lvgl
        waveshare__esp32_s3_touch_amoled_2_06)
