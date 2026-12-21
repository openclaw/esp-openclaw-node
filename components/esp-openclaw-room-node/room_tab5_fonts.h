#pragma once

#include "lvgl.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

/* Both Waveshare boards also enable Montserrat 28. Keep the subsets off S3. */
#if defined(CONFIG_IDF_TARGET_ESP32P4) || defined(ROOM_TAB5_HOST_TEST)
#define ROOM_TAB5_LATIN 1
#else
#define ROOM_TAB5_LATIN 0
#endif

const lv_font_t *room_tab5_font_28(void);
const lv_font_t *room_tab5_font_36(void);
