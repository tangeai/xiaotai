// SPDX-License-Identifier: MIT
#include "lcd_face_live.h"
#include "lcd_face.h"
#include "xiaotai/port/os.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>

static unsigned paints;
static int64_t cost_us;

int64_t fixture_time_us(void)
{
    static int64_t now;
    return now += cost_us;
}

xiaotai_err_t fixture_painter(const xiaotai_ui_host_t *host, void *widget,
                             xiaotai_ui_paint_fn_t paint, xiaotai_ui_paint_prepare_fn_t prepare, void *ctx)
{
    (void)host;
    assert(widget && paint && prepare && ctx);
    return XIAOTAI_OK;
}

uint32_t fixture_paint(const xiaotai_ui_host_t *host, void *widget,
                       const xiaotai_ui_surface_rect_t *areas, size_t count)
{
    (void)host;
    assert(!lv_obj_has_flag(widget, LV_OBJ_FLAG_HIDDEN));
    assert(areas && count && count <= LCD_FACE_REGIONS);
    ++paints;
    return (1U << count) - 1U;
}

int main(void)
{
    lv_init();
    lv_display_t *display = lv_display_create(320, 240);
    assert(display);
    const xiaotai_theme_lcd_variant_t variant = {
        .features = XIAOTAI_THEME_LCD_EMOTION | XIAOTAI_THEME_LCD_DIRECT_EMOTION};
    lcd_state_t s = {.variant = &variant, .asleep = true};
    assert(lcd_face_live_start(&s) == XIAOTAI_OK);
    lv_obj_t *image = lcd_face_live_build_in(&s, lv_screen_active(),
                                             (lcd_box_t){0, 0, LCD_FACE_WIDTH, LCD_FACE_HEIGHT});
    assert(image && lv_obj_has_flag(image, LV_OBJ_FLAG_HIDDEN));
    s.layers[XIAOTAI_LAYER_PAGE].face = image;
    /* Attach asleep so the first visible tick, not set(), lays out the first frame. */
    lcd_face_live_set(&s, &(xiaotai_view_t){.emotion = "happy"}, &(xiaotai_ui_scene_t){0});
    assert(lcd_face_live_tick(&s, 0) == 0 && paints == 0);
    s.asleep = false;
    assert(lcd_face_live_tick(&s, 1) == LCD_FACE_FRAME_MS);
    const unsigned first = paints;

    uint32_t delay = 0;
    for (unsigned i = 0; i < 64; ++i) delay = lcd_face_live_tick(&s, 2);
    fprintf(stderr, "first paints=%u, delay after early ticks=%u ms\n", first, (unsigned)delay);
    assert(first == 1 && paints == first);
    assert(delay == LCD_FACE_FRAME_MS - 1);

    /* A real window of expensive frames must still slow the animation down. */
    cost_us = 24000;
    for (unsigned i = 1; i < 16; ++i) delay = lcd_face_live_tick(&s, 1 + i * (LCD_FACE_FRAME_MS - 1));
    assert(delay > LCD_FACE_FRAME_MS);
    lv_obj_delete(image);
    lcd_face_live_stop(&s);
    lv_display_delete(display);
    lv_deinit();
    return 0;
}
