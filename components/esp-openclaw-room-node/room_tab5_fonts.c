#include "room_tab5_fonts.h"

#if ROOM_TAB5_LATIN && (LV_FONT_MONTSERRAT_28 || LV_FONT_MONTSERRAT_36)
static const lv_font_t *with_latin(lv_font_t *font, const lv_font_t *base, const lv_font_t *latin)
{
    if (!font->fallback) {
        *font = *base;
        /* LVGL lays out fallback glyphs using the primary font's baseline. */
        int ascent = LV_MAX(base->line_height - base->base_line, latin->line_height - latin->base_line);
        font->base_line = LV_MAX(base->base_line, latin->base_line);
        font->line_height = ascent + font->base_line;
        font->fallback = latin;
    }
    return font;
}
#endif

const lv_font_t *room_tab5_font_28(void)
{
#if ROOM_TAB5_LATIN && LV_FONT_MONTSERRAT_28
    LV_FONT_DECLARE(room_font_latin_ext_28);
    static lv_font_t font;
    return with_latin(&font, &lv_font_montserrat_28, &room_font_latin_ext_28);
#elif LV_FONT_MONTSERRAT_28
    return &lv_font_montserrat_28;
#else
    return &lv_font_montserrat_14;
#endif
}

const lv_font_t *room_tab5_font_36(void)
{
#if ROOM_TAB5_LATIN && LV_FONT_MONTSERRAT_36
    LV_FONT_DECLARE(room_font_latin_ext_36);
    static lv_font_t font;
    return with_latin(&font, &lv_font_montserrat_36, &room_font_latin_ext_36);
#elif LV_FONT_MONTSERRAT_36
    return &lv_font_montserrat_36;
#else
    return room_tab5_font_28();
#endif
}
