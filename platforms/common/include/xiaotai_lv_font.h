#pragma once
#include "lvgl.h"
#ifndef XIAOTAI_PRODUCT_FONT_SIZE
#error "Missing layout font selection"
#endif
#if XIAOTAI_PRODUCT_FONT_SIZE == 0
#define XIAOTAI_PRODUCT_FONT (*LV_FONT_DEFAULT)
#elif XIAOTAI_PRODUCT_FONT_SIZE == 24
LV_FONT_DECLARE(ui_font_cn_24);
#define XIAOTAI_PRODUCT_FONT ui_font_cn_24
#elif XIAOTAI_PRODUCT_FONT_SIZE == 16
LV_FONT_DECLARE(ui_font_cn_16);
#define XIAOTAI_PRODUCT_FONT ui_font_cn_16
#else
#error "Select a supported product font size"
#endif
