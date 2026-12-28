// SPDX-License-Identifier: MIT
#include "xiaotai/ui_live.h"
#include "xiaotai/ui_theme.h"
#if XIAOTAI_UI_LVGL
#include "theme_routes.h"
#endif
#include <assert.h>

static void check_themes(xiaotai_live_options_t selection)
{
    xiaotai_application_t app = {0};
    assert(selection.ui_app && selection.ui_app(&app) == XIAOTAI_OK);
    for (size_t i = 0; i < selection.module_count; ++i)
        assert(selection.modules[i]->init() == XIAOTAI_OK);
    xiaotai_ui_surface_t surface = {.width=320, .height=240, .pixel_format=XIAOTAI_UI_SURFACE_PIXEL_RGB565};
#if XIAOTAI_UI_LVGL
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

int main(void)
{
    const xiaotai_live_display_t panel = {.width=368, .height=448, .strip_rows=16, .present=present};
    assert(xiaotai_live_ui_install(&panel) == XIAOTAI_OK);
    xiaotai_live_ui_provider_t ui;
    assert(!xiaotai_live_ui_companion_bind(NULL, NULL, &ui));
    check_themes(ui.options);
    ui.cleanup();
    xiaotai_live_ui_reset();
    return 0;
}
