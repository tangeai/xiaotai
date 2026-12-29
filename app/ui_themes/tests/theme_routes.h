// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/theme_compact.h"
#include "xiaotai/theme_lcd320.h"
#include "xiaotai/theme_lcd480.h"
#include <assert.h>
#include <string.h>

/* Exercise the same boundaries on the real provider and the replay registries. */
static void check_theme_routes(void)
{
    static const struct {
        uint16_t width, height;
        const xiaotai_theme_t *expected;
    } cases[] = {
        {300, 300, &xiaotai_theme_compact}, {300, 480, &xiaotai_theme_compact},
        {319, 400, &xiaotai_theme_compact}, {320, 320, &xiaotai_theme_compact},
        {320, 480, &xiaotai_theme_compact}, {368, 448, &xiaotai_theme_compact},
        {478, 478, &xiaotai_theme_compact}, {478, 480, &xiaotai_theme_compact},
        {479, 480, &xiaotai_theme_compact}, {480, 480, &xiaotai_theme_compact},
        {480, 320, &xiaotai_theme_lcd480}, {480, 479, &xiaotai_theme_lcd480},
        {320, 240, &xiaotai_theme_lcd320}, {448, 368, &xiaotai_theme_lcd320},
        {479, 478, &xiaotai_theme_lcd320}, {299, 300, NULL}, {299, 448, NULL},
        {368, 481, NULL}, {481, 481, NULL}, {720, 720, NULL},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        const xiaotai_ui_surface_t d = {.width = cases[i].width, .height = cases[i].height,
                                       .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565};
        const bool compact = cases[i].expected == &xiaotai_theme_compact;
        assert(xiaotai_theme_compact.match(&d) == (compact ? 90 : 0));
        assert(xiaotai_ui_theme_select(&d) == cases[i].expected);
        if (compact) {
            assert(xiaotai_theme_lcd320.match(&d) < 90);
            assert(!xiaotai_theme_lcd480.match(&d));
        }
    }
    xiaotai_ui_surface_t full = {.width = 480, .height = 480, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
                                  .flags = XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE | XIAOTAI_UI_SURFACE_EVEN_ROWS |
                                           XIAOTAI_UI_SURFACE_SWAP_BYTES | XIAOTAI_UI_SURFACE_HAS_TOUCH};
    const xiaotai_theme_t *square = xiaotai_ui_theme_select(&full);
    assert(square && !strcmp(square->name, "lcd480-square") && square->clock_on_home);
    assert(!xiaotai_theme_lcd480.match(&full) && xiaotai_theme_compact.match(&full) == 90);
    full.flags |= XIAOTAI_UI_SURFACE_ROUND;
    assert(xiaotai_ui_theme_select(&full) == &xiaotai_theme_compact);
    full.flags = XIAOTAI_UI_SURFACE_FULL_UI_LIMITED;
    assert(xiaotai_ui_theme_select(&full) == &xiaotai_theme_compact);
    full.flags = XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE | XIAOTAI_UI_SURFACE_SLOW_REFRESH;
    assert(!xiaotai_ui_theme_select(&full));
    full.flags = XIAOTAI_UI_SURFACE_FULL_UI_CAPABLE;
    full.width = 368;
    full.height = 448;
    assert(xiaotai_ui_theme_select(&full) == &xiaotai_theme_compact);
    xiaotai_ui_surface_t d = {.width = 368, .height = 448, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
                              .flags = XIAOTAI_UI_SURFACE_SLOW_REFRESH};
    assert(!xiaotai_ui_theme_select(&d));
    d.flags = 0;
    d.pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888;
    assert(!xiaotai_ui_theme_select(&d));
    /* The square large-panel profile is XRGB8888 only. */
    d.mode = XIAOTAI_UI_SURFACE_PARTIAL;
    d.width = d.height = 480;
    assert(!xiaotai_ui_theme_select(&d));
    d.width = d.height = 481;
    assert(xiaotai_ui_theme_select(&d) == &xiaotai_theme_lcd480);
    d.width = d.height = 720;
    assert(xiaotai_ui_theme_select(&d) == &xiaotai_theme_lcd480);
}
