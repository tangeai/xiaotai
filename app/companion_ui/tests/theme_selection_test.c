// SPDX-License-Identifier: MIT
#include "xiaotai/ui_live.h"
#include "xiaotai/ui_theme.h"
#undef NDEBUG
#include <assert.h>
#if XIAOTAI_UI_LVGL && !defined(TEST_NO_THEMES)
#include "theme_routes.h"

static void check_dual_eye(void)
{
    const xiaotai_ui_surface_t d = {.width = 320, .height = 160, .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565};
    const xiaotai_theme_t *eyes = xiaotai_ui_theme_select(&d);
    assert(eyes && !strcmp(eyes->name, "dual_eye") && eyes->match(&d) == 100 && eyes->stack_bytes >= 8192U);
    assert(!eyes->match(NULL));
    assert(!xiaotai_theme_lcd320.match(&d) && !xiaotai_theme_compact.match(&d) && !xiaotai_theme_lcd480.match(&d));
    static const struct {
        uint16_t width, height;
        uint32_t flags;
        const xiaotai_theme_t *expected;
    } cases[] = {
        {320, 160, XIAOTAI_UI_SURFACE_HAS_TOUCH, NULL},
        {320, 160, XIAOTAI_UI_SURFACE_SLOW_REFRESH, NULL},
        {319, 160, 0, NULL}, {321, 160, 0, NULL}, {320, 159, 0, NULL}, {320, 161, 0, NULL},
        {320, 240, 0, &xiaotai_theme_lcd320}, {320, 240, XIAOTAI_UI_SURFACE_HAS_TOUCH, &xiaotai_theme_lcd320},
        {368, 448, 0, &xiaotai_theme_compact}, {480, 320, 0, &xiaotai_theme_lcd480}, {720, 720, 0, NULL},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        xiaotai_ui_surface_t other = d;
        other.width = cases[i].width;
        other.height = cases[i].height;
        other.flags = cases[i].flags;
        assert(!eyes->match(&other));
        assert(xiaotai_ui_theme_select(&other) == cases[i].expected);
    }
    xiaotai_ui_surface_t other = d;
    other.pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888;
    assert(!eyes->match(&other));
    other.width = other.height = 720;
    other.mode = XIAOTAI_UI_SURFACE_PARTIAL;
    assert(!eyes->match(&other) && xiaotai_ui_theme_select(&other) == &xiaotai_theme_lcd480);
}
#endif

static void check_themes(xiaotai_live_options_t selection)
{
    xiaotai_application_t app = {0};
    assert(selection.ui_app && selection.ui_app(&app) == XIAOTAI_OK);
    for (size_t i = 0; i < selection.module_count; ++i)
        assert(selection.modules[i]->init() == XIAOTAI_OK);
    xiaotai_ui_surface_t surface = {.width=320, .height=240, .pixel_format=XIAOTAI_UI_SURFACE_PIXEL_RGB565};
#if XIAOTAI_UI_LVGL && !defined(TEST_NO_THEMES)
    assert(xiaotai_ui_theme_select(&surface) == &xiaotai_theme_lcd320);
    surface.width = 368;
    surface.height = 448;
    assert(xiaotai_ui_theme_select(&surface) == &xiaotai_theme_compact);
    check_theme_routes();
    surface.width = 800;
    surface.height = 480;
    assert(xiaotai_ui_theme_select(&surface) == &xiaotai_theme_lcd480);
    surface.flags = XIAOTAI_UI_SURFACE_SLOW_REFRESH;
#else
    assert(xiaotai_ui_theme_count() == 0);
    assert(!xiaotai_ui_theme_select(&surface));
    surface.width = 368;
    surface.height = 448;
#endif
    assert(!xiaotai_ui_theme_select(&surface));
}

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    (void)x; (void)y; (void)w; (void)h; (void)pixels;
    return XIAOTAI_OK;
}

static void check_panel(uint16_t width, uint16_t height)
{
    const xiaotai_live_display_t panel = {.width=width, .height=height, .strip_rows=16, .present=present};
    assert(xiaotai_live_ui_install(&panel) == XIAOTAI_OK);
    xiaotai_live_ui_provider_t ui;
    assert(!xiaotai_live_ui_companion_bind(NULL, NULL, &ui));
    check_themes(ui.options);
#if XIAOTAI_UI_LVGL && !defined(TEST_NO_THEMES)
    if (height == 160) check_dual_eye();
#endif
    ui.cleanup();
    xiaotai_live_ui_reset();
}

int main(void)
{
    check_panel(368, 448);
    check_panel(320, 160);
    return 0;
}
