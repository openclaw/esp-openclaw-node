#include "room_tab5_fonts.h"

#if LV_FONT_MONTSERRAT_28
LV_FONT_DECLARE(room_font_latin_ext_28);
#endif

#if LV_FONT_MONTSERRAT_36
LV_FONT_DECLARE(room_font_latin_ext_36);
#endif

const lv_font_t *room_tab5_font_28(void)
{
#if LV_FONT_MONTSERRAT_28
    static lv_font_t font;
    static bool initialized;
    if (!initialized) {
        font = lv_font_montserrat_28;
        font.fallback = &room_font_latin_ext_28;
        initialized = true;
    }
    return &font;
#else
    return &lv_font_montserrat_14;
#endif
}

const lv_font_t *room_tab5_font_36(void)
{
#if LV_FONT_MONTSERRAT_36
    static lv_font_t font;
    static bool initialized;
    if (!initialized) {
        font = lv_font_montserrat_36;
        font.fallback = &room_font_latin_ext_36;
        initialized = true;
    }
    return &font;
#else
    return room_tab5_font_28();
#endif
}
