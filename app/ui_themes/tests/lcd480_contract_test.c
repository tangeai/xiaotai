// SPDX-License-Identifier: MIT
/* Public declarations only. No theme internals or display hardware. */
#include "xiaotai/theme_lcd480.h"
#include "xiaotai/theme_lcd.h"
#include "xiaotai/live_types.h"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

/* Keep the signature and both kinds of geometry under test. */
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
    xiaotai_ui_surface_rect_t area = {0};
    assert(xiaotai_theme_lcd480.match(&s) == 100);
    assert(!xiaotai_theme_lcd480_video_area(&s, &area));
    assert(!area.x && area.y == 82 && area.width == 720 && area.height == 512);
    assert(xiaotai_theme_lcd480_video_area(NULL, &area) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_theme_lcd480_video_area(&s, NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_ui_surface_t other = s;
    other.rotation = 4;
    assert(xiaotai_theme_lcd480_video_area(&other, &area) == XIAOTAI_ERR_INVALID_ARG);
    other.rotation = 1;
    assert(xiaotai_theme_lcd480_video_area(&other, &area) == XIAOTAI_ERR_NOT_SUPPORTED);
    const unsigned excluded[] = {XIAOTAI_UI_SURFACE_ROUND, XIAOTAI_UI_SURFACE_SLOW_REFRESH,
                                 XIAOTAI_UI_SURFACE_SWAP_BYTES};
    for (size_t i = 0; i < sizeof excluded / sizeof *excluded; ++i) {
        other = s;
        other.flags = excluded[i];
        assert(!xiaotai_theme_lcd480.match(&other));
        assert(xiaotai_theme_lcd480_video_area(&other, &area) == XIAOTAI_ERR_NOT_SUPPORTED);
    }
    assert(!area.x && area.y == 82 && area.width == 720 && area.height == 512);
    const unsigned sides[] = {480, 481, 719, 16383, 16384};
    for (size_t i = 0; i < sizeof sides / sizeof *sides; ++i) {
        other = s;
        other.width = other.height = sides[i];
        if (!i || i == 4) {
            assert(!xiaotai_theme_lcd480.match(&other));
            continue;
        }
        assert(xiaotai_theme_lcd480.match(&other) == 60);
        assert(!xiaotai_theme_lcd480_video_area(&other, &area));
        assert(!area.x && area.width == sides[i] && area.y == 82 * sides[i] / 720);
        assert(area.y + area.height == (int)(594 * sides[i] / 720));
    }
    other = s;
    other.pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565;
    assert(!xiaotai_theme_lcd480.match(&other));
    other.width = 480;
    other.height = 320;
    assert(xiaotai_theme_lcd480.match(&other) == 100);
    assert(!xiaotai_theme_lcd480_video_area(&other, &area));
    assert(!area.x && !area.y && area.width == 480 && area.height == 320);
    other.width = other.height = other.phys_width = other.phys_height = 480;
    assert(xiaotai_theme_lcd480_video_area(&other, &area) == XIAOTAI_ERR_NOT_SUPPORTED);
    other.flags = XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE;
    assert(!xiaotai_theme_lcd480.match(&other)); /* Separate lcd480-square registration. */
    assert(!xiaotai_theme_lcd480_video_area(&other, &area));
    assert(!area.x && !area.y && area.width == 480 && area.height == 480);
    other.flags |= XIAOTAI_UI_SURFACE_FULL_UI_LIMITED;
    assert(xiaotai_theme_lcd480_video_area(&other, &area) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!area.x && !area.y && area.width == 480 && area.height == 480);
    assert(xiaotai_ui_surface_register(&s, NULL, &index) == XIAOTAI_OK && index == 0);
    assert(xiaotai_ui_video_set(index, NULL, 1) == XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_ui_video_source_t empty = {0};
    assert(xiaotai_ui_video_set(index, &empty, 1) == XIAOTAI_ERR_INVALID_ARG);
    void *state = &s;
    assert(xiaotai_theme_lcd_start(NULL, NULL, &state) == XIAOTAI_ERR_INVALID_ARG && !state);
    xiaotai_ui_reset();
    return 0;
}
