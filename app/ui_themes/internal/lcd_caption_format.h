// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "lvgl.h"

/* Theme-private formatting before measuring and paging a talk caption. */
void lcd_format_caption(char *out, size_t capacity, const char *text, const lv_font_t *font);
