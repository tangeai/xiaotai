// SPDX-License-Identifier: MIT
#include "xiaotai/theme_lcd320.h"
#include "lvgl.h"

/* Colour displays from the 320 x 240 layout up to just below the 480 x 320
 * theme, either way up: the kit scales its logical layout to the display.
 * This theme keeps no full-screen picture, so it also fits boards without
 * external RAM. */
static int match(const xiaotai_ui_surface_t *display)
{
    if (!display || display->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565 || (display->flags & XIAOTAI_UI_SURFACE_SLOW_REFRESH) ||
        display->width < XIAOTAI_THEME_LCD_LOGICAL_WIDTH || display->height < XIAOTAI_THEME_LCD_LOGICAL_HEIGHT ||
        display->width >= 480 || display->height >= 479) return 0;
    return display->width == XIAOTAI_THEME_LCD_LOGICAL_WIDTH &&
           display->height == XIAOTAI_THEME_LCD_LOGICAL_HEIGHT ? 100 : 60;
}

/* The kit positions this image behind status and touch controls. Its
 * transparent mask stays in read-only storage. The live painter owns RGB. */
static void *video_region(void *self, const xiaotai_ui_host_t *host, void *parent)
{
    (void)self;
    (void)host;
    enum { WIDTH = 320, HEIGHT = 240, STRIDE = WIDTH / 8 };
    static const uint8_t blank[STRIDE * HEIGHT] = {0};
    static const lv_image_dsc_t image = {
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_A1,
                   .w = WIDTH, .h = HEIGHT, .stride = STRIDE},
        .data_size = sizeof(blank), .data = blank,
    };
    lv_obj_t *widget = lv_image_create(parent);
    if (!widget) return NULL;
    lv_image_set_src(widget, &image);
    lv_obj_set_size(widget, WIDTH, HEIGHT);
    lv_obj_remove_flag(widget, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return widget;
}

static xiaotai_err_t start(const xiaotai_ui_host_t *host, void **state)
{
    static const xiaotai_theme_lcd_variant_t variant = {
        .features = XIAOTAI_THEME_LCD_EMOTION | XIAOTAI_THEME_LCD_DIRECT_EMOTION | XIAOTAI_THEME_LCD_HOME_CLOCK};
    static const xiaotai_theme_lcd_variant_t landscape = {
        .features = XIAOTAI_THEME_LCD_EMOTION | XIAOTAI_THEME_LCD_DIRECT_EMOTION | XIAOTAI_THEME_LCD_HOME_CLOCK,
        .video_region = video_region};
    const xiaotai_ui_surface_t *d = xiaotai_ui_host_display(host);
    return xiaotai_theme_lcd_start(host, d && d->width == 320 && d->height == 240 ? &landscape : &variant, state);
}

const xiaotai_theme_t xiaotai_theme_lcd320 = {
    .name = XIAOTAI_THEME_LCD320_NAME, .backend = XIAOTAI_UI_BACKEND_LVGL, .match = match, .start = start,
    .render = xiaotai_theme_lcd_render, .tick = xiaotai_theme_lcd_tick, .sleep = xiaotai_theme_lcd_sleep,
    .controls = xiaotai_theme_lcd_controls, .stop = xiaotai_theme_lcd_stop, .report = xiaotai_theme_lcd_report,
    .stack_bytes = XIAOTAI_THEME_LCD_STACK_BYTES, .clock_on_home = true,
    .farewell = xiaotai_theme_lcd_farewell, .sleep_sooner = xiaotai_theme_lcd_sleep_sooner,
};

xiaotai_err_t xiaotai_engine_theme_lcd320_init(void)
{
    return xiaotai_ui_theme_register(&xiaotai_theme_lcd320);
}
