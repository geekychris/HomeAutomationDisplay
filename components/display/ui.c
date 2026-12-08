#include "ui.h"
#include "sdkconfig.h"

ui_t UI;

#define F(n) (&lv_font_montserrat_##n)

void ui_init(int w, int h)
{
    UI.w = w;
    UI.h = h;
    const float sx = w / 320.0f, sy = h / 240.0f;
    UI.s = sx < sy ? sx : sy;
    UI.cols = w >= 800 ? 4 : 2;
    ui_fonts(UI.s, &UI.small, &UI.body, &UI.mid, &UI.big);
    UI.huge = F(48);
}

void ui_fonts(float s, const lv_font_t **small, const lv_font_t **body, const lv_font_t **mid, const lv_font_t **big)
{
    // The 320x240 set, always built (sdkconfig.defaults).
    *small = F(12); *body = F(14); *mid = F(20); *big = F(28);
#if CONFIG_LV_FONT_MONTSERRAT_16 && CONFIG_LV_FONT_MONTSERRAT_18 && CONFIG_LV_FONT_MONTSERRAT_24 && CONFIG_LV_FONT_MONTSERRAT_36
    if (s >= 1.2f && s < 2.0f) {
        *small = F(16); *body = F(18); *mid = F(24); *big = F(36);
    }
#endif
#if CONFIG_LV_FONT_MONTSERRAT_24 && CONFIG_LV_FONT_MONTSERRAT_28 && CONFIG_LV_FONT_MONTSERRAT_36
    // 48 is the biggest built-in Montserrat, so readings stop growing there.
    if (s >= 2.0f) {
        *small = F(24); *body = F(28); *mid = F(36); *big = F(48);
    }
#endif
}
