// SPDX-License-Identifier: MIT
/* Public declarations only. No theme internals or display hardware. */
#include "xiaotai/theme_lcd480.h"
#include "xiaotai/theme_lcd.h"
#include "xiaotai/live_types.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

/* Check the new query without requiring its implementation at link time. */
typedef xiaotai_err_t (*video_area_fn)(const xiaotai_ui_surface_t *, xiaotai_ui_surface_rect_t *);
_Static_assert(_Generic(&xiaotai_theme_lcd480_video_area, video_area_fn: 1, default: 0),
               "layout and video adapter must agree on the destination rectangle");
_Static_assert(XIAOTAI_THEME_LCD480_SQUARE_MIN == 481U, "keep compact squares separate");
_Static_assert(XIAOTAI_THEME_LCD480_SQUARE_DESIGN == 720U, "native square layout");
_Static_assert(XIAOTAI_THEME_LCD480_SQUARE_MAX * 4U <= UINT16_MAX &&
               (XIAOTAI_THEME_LCD480_SQUARE_MAX + 1U) * 4U > UINT16_MAX,
               "packed row must fit the drawing library stride");
_Static_assert(XIAOTAI_UI_SURFACE_PIXEL_RGB565 == 0 && XIAOTAI_UI_SURFACE_PIXEL_XRGB8888 == 4,
               "retain surface v1 pixel values");
_Static_assert(_Generic(((xiaotai_ui_draw_target_t *)0)->stride, uint32_t: 1, default: 0),
               "video clipping retains the full byte stride");

typedef xiaotai_err_t (*copy_fn)(uint64_t, const xiaotai_ui_surface_buffer_t *, uint8_t,
                                 bool, uint64_t *, bool *);
_Static_assert(_Generic((xiaotai_live_video_copy_fn)0, copy_fn: 1, default: 0),
               "whole-canvas copy uses media generation and sequence, never a clipped draw target");

static int present(void *ctx, const xiaotai_ui_surface_rect_t *rect,
                   const xiaotai_ui_surface_buffer_t *src)
{
    (void)ctx;
    (void)rect;
    (void)src;
    assert(0 && "registration must not present");
    return XIAOTAI_UI_SURFACE_ERR_FAIL;
}

int main(void)
{
    xiaotai_ui_surface_t s = {
        .version = XIAOTAI_UI_SURFACE_VERSION, .size = sizeof(s),
        .phys_width = 720, .phys_height = 720,
        .width = XIAOTAI_THEME_LCD480_SQUARE_DESIGN, .height = XIAOTAI_THEME_LCD480_SQUARE_DESIGN,
        .mode = XIAOTAI_UI_SURFACE_PARTIAL, .strip_rows = 40, .ops.present = present,
        .pixel_format = UINT8_MAX
    };
    uint8_t index = UINT8_MAX;
    assert(xiaotai_ui_surface_register(&s, NULL, &index) == XIAOTAI_ERR_INVALID_ARG);
    assert(index == UINT8_MAX);
    s.pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888;
    assert(xiaotai_ui_surface_register(&s, NULL, &index) == XIAOTAI_OK && index == 0);
    assert(xiaotai_ui_video_set(index, NULL, 1) == XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_ui_video_source_t empty = {0};
    assert(xiaotai_ui_video_set(index, &empty, 1) == XIAOTAI_ERR_INVALID_ARG);
    void *state = &s;
    assert(xiaotai_theme_lcd_start(NULL, NULL, &state) == XIAOTAI_ERR_INVALID_ARG && !state);
    xiaotai_ui_reset();
    return 0;
}
