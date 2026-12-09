#pragma once

#include "lvgl.h"

/* Tab5 reading fonts: wrap LVGL's built-in Montserrat 28/36 with a
 * Latin-1 + Latin-Extended-A (U+00A0..U+017F) fallback so Turkish and other
 * European diacritics render natively alongside ASCII and LV_SYMBOL icons. */
const lv_font_t *room_tab5_font_28(void);
const lv_font_t *room_tab5_font_36(void);
