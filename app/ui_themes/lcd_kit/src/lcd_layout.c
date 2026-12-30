// SPDX-License-Identifier: MIT
#include "lcd_internal.h"
#include "xiaotai/theme_lcd.h"

/* Clip before multiplying. For negative edges the clipped floor is zero. */
static int32_t edge(int64_t value, int32_t extent, int32_t side)
{
    if (value <= 0) return 0;
    if (value >= extent) return side;
    return (int32_t)(value * side / extent);
}

lcd_box_t lcd_scale(const lcd_layout_t *layout, lcd_box_t logical)
{
    const int32_t w = layout->width, h = layout->height;
    if (w == h && w > 480) {
        const int32_t x = edge(logical.x, XIAOTAI_THEME_LCD_LOGICAL_WIDTH, w);
        const int32_t y = edge(logical.y, XIAOTAI_THEME_LCD_LOGICAL_HEIGHT, h);
        const int32_t right = edge((int64_t)logical.x + logical.width, XIAOTAI_THEME_LCD_LOGICAL_WIDTH, w);
        const int32_t bottom = edge((int64_t)logical.y + logical.height, XIAOTAI_THEME_LCD_LOGICAL_HEIGHT, h);
        return (lcd_box_t){x, y, right > x ? right - x : 0, bottom > y ? bottom - y : 0};
    }
    return (lcd_box_t){logical.x * w / (int32_t)XIAOTAI_THEME_LCD_LOGICAL_WIDTH,
                       logical.y * h / (int32_t)XIAOTAI_THEME_LCD_LOGICAL_HEIGHT,
                       logical.width * w / (int32_t)XIAOTAI_THEME_LCD_LOGICAL_WIDTH,
                       logical.height * h / (int32_t)XIAOTAI_THEME_LCD_LOGICAL_HEIGHT};
}

lcd_box_t lcd_face_box(const lcd_layout_t *layout, int32_t width, int32_t height, bool preview)
{
    /* Portrait and small square displays have extra height, not extra room
     * beside the phone shortcut. Centre the same 3:2 stage for paint and hit. */
    const bool fit_width = layout->width < layout->height ||
                           (layout->width == layout->height && layout->width <= 480);
    const int32_t stage = fit_width ? layout->width * 2 / 3 : layout->height;
    int32_t w = width * stage / (int32_t)XIAOTAI_THEME_LCD_LOGICAL_HEIGHT;
    int32_t h = height * stage / (int32_t)XIAOTAI_THEME_LCD_LOGICAL_HEIGHT;
    if (w > layout->width) {
        h = h * layout->width / w;
        w = layout->width;
    }
    const int32_t y = preview ? (layout->height - stage) / 2 + 48 * stage / (int32_t)XIAOTAI_THEME_LCD_LOGICAL_HEIGHT
                              : (layout->height - h) / 2;
    return (lcd_box_t){(layout->width - w) / 2, y, w, h};
}

static const lcd_touch_t touch_design = {
    .row = 44, .two_lines = 48, .form_row = 48, .foot = 38, .tab = 30, .dialog_row = 40, .header = 40, .circle = 48,
    .home_phone = 46, .home_phone_y = 136, .pager_w = 36, .pager_h = 52, .dialog_w = 272, .dialog_max = 224,
};
static const lcd_touch_t touch_small = {
    .row = 52, .two_lines = 58, .form_row = 56, .foot = 46, .tab = 38, .dialog_row = 50, .header = 52, .circle = 60,
    .home_phone = 56, .home_phone_y = 178, .pager_w = 44, .pager_h = 84, .dialog_w = 300, .dialog_max = 232,
};

const lcd_touch_t *lcd_touch(const lcd_state_t *s)
{
    const unsigned shorter = s->layout.width < s->layout.height ? s->layout.width : s->layout.height;
    return shorter <= XIAOTAI_THEME_LCD_LOGICAL_HEIGHT ? &touch_small : &touch_design;
}

void lcd_place(lv_obj_t *obj, lcd_box_t box)
{
    lv_obj_set_pos(obj, box.x, box.y);
    lv_obj_set_size(obj, box.width, box.height);
}
