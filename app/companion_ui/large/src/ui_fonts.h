// SPDX-License-Identifier: MIT
#ifndef APP_UI_FONTS_H
#define APP_UI_FONTS_H
#include "lvgl.h"
#if !LV_FONT_MONTSERRAT_24
#error "The companion text font requires LV_FONT_MONTSERRAT_24=1"
#endif
#ifdef __cplusplus
extern "C" {
#endif

extern const lv_font_t ui_font_24;
extern const lv_font_t ui_font_28;
extern const lv_font_t ui_font_caption_28;
extern const lv_font_t ui_font_36;
extern const lv_font_t ui_font_clock_112;

#ifdef __cplusplus
}
#endif
#endif
