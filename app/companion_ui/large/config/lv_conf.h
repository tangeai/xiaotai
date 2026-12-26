// SPDX-License-Identifier: MIT
#ifndef LV_CONF_H
#define LV_CONF_H

/* Large touch panel. Match the common renderer on the wire and keep all
 * allocation in the application budget, including draw and font scratch. */
#define LV_COLOR_DEPTH 32
#define LV_DRAW_BUF_STRIDE_ALIGN 1
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CUSTOM
#define LV_DEF_REFR_PERIOD 20
#define LV_DPI_DEF 160
#define LV_USE_LOG 1
#define LV_LOG_LEVEL LV_LOG_LEVEL_WARN
#define LV_LOG_PRINTF 1
#define LV_USE_ASSERT_NULL 1
#define LV_USE_ASSERT_MALLOC 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_24 1
#define LV_FONT_MONTSERRAT_48 1
#define LV_FONT_FMT_TXT_LARGE 1
#define LV_FONT_DEFAULT &lv_font_montserrat_24
#define LV_USE_THEME_DEFAULT 1
#define LV_BUILD_EXAMPLES 0
#define LV_BUILD_DEMOS 0

#endif
