#pragma once
#include "lvgl.h"

/* Include after the board's logical-coordinate adapters. Both ports supply
 * product snapshots and dispatch clicks; ownership stays with the LVGL tree. */
static inline lv_obj_t *xt_page_label(lv_obj_t *parent, const char *text,
                                     lv_coord_t x, lv_coord_t y, lv_coord_t width,
                                     lv_color_t color, const lv_font_t *font)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(label, width);
    lv_obj_set_pos(label, x, y);
    lv_obj_set_style_text_color(label, color, 0);
    lv_obj_set_style_text_font(label, font, 0);
    return label;
}

static inline lv_obj_t *xt_page_button(lv_obj_t *parent, const char *text,
                                      lv_coord_t x, lv_coord_t y, lv_coord_t width,
                                      lv_coord_t height, const lv_font_t *font)
{
    lv_obj_t *button = lv_btn_create(parent);
    lv_obj_set_pos(button, x, y);
    lv_obj_set_size(button, width, height);
    lv_obj_set_style_radius(button, 12, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17313D), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x205064), LV_STATE_PRESSED);
    lv_obj_t *label = lv_label_create(button);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_center(label);
    return button;
}

/* The desktop reserves space for its inline call controls. */
static inline lv_obj_t *xt_ai_history(lv_obj_t *screen, lv_coord_t top, lv_coord_t height)
{
    lv_obj_t *panel = lv_obj_create(screen);
    lv_obj_set_pos(panel, 10, top);
    lv_obj_set_size(panel, 300, height);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x102832), 0);
    lv_obj_set_style_bg_opa(panel, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_radius(panel, 10, 0);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(panel, LV_SCROLLBAR_MODE_AUTO);
    return panel;
}

static inline void xt_dot_mouth(lv_color_t *pixels, int stride, uint32_t bg, uint32_t columns, lv_coord_t x, lv_coord_t y)
{
    static lv_color_t palette[7];
    static bool palette_ready;
    if (!palette_ready) {
        for (unsigned row = 0; row < 7U; ++row)
            palette[row] = lv_color_hex(row < 3U ? 0x55B8C4 :
                                        row < 5U ? 0x72C79B : 0xD8B66A);
        palette_ready = true;
    }
    lv_color_t background = lv_color_hex(bg);
    for (unsigned row = 0; row < 36U; ++row)
        for (unsigned col = 0; col < 66U; ++col)
            pixels[(y + row) * stride + x + col] = background;
    for (unsigned col = 0; col < 7U; ++col) {
        unsigned height = (columns >> (col * 4U)) & 15U;
        if (height > 7U) height = 7U;
        if (height == 0U) height = 1U;
        for (unsigned row = 0; row < height; ++row)
            for (unsigned dy = 0; dy < 4U; ++dy)
                for (unsigned dx = 0; dx < 4U; ++dx)
                    pixels[(y + 32U - row * 5U + dy) * stride +
                                         x + 6U + col * 9U + dx] = palette[row];
    }
}
