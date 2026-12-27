// SPDX-License-Identifier: MIT
#include "xiaotai/app_start.h"
#include "xiaotai/esp_app.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/theme_lcd320.h"
#include "xiaotai/theme_lcd480.h"
#include <assert.h>

static xiaotai_live_options_t selection;

xiaotai_err_t xiaotai_live_options_install(const xiaotai_live_options_t *options)
{
    return xiaotai_live_options_resolve(options, &selection);
}

void xiaotai_app_start(const char *url, void (*boot)(void))
{
    (void)url;
    (void)boot;
    xiaotai_application_t app = {0};
    assert(selection.ui_app && selection.ui_app(&app) == XIAOTAI_OK);
    for (size_t i = 0; i < selection.module_count; ++i)
        assert(selection.modules[i]->init() == XIAOTAI_OK);
    xiaotai_ui_surface_t surface = {.width=320, .height=240, .pixel_format=XIAOTAI_UI_SURFACE_PIXEL_RGB565};
    assert(xiaotai_ui_theme_select(&surface) == &xiaotai_theme_lcd320);
    surface.width = 800;
    surface.height = 480;
    assert(xiaotai_ui_theme_select(&surface) == &xiaotai_theme_lcd480);
    surface.flags = XIAOTAI_UI_SURFACE_SLOW_REFRESH;
    assert(!xiaotai_ui_theme_select(&surface));
}

static xiaotai_err_t present(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    (void)x; (void)y; (void)w; (void)h; (void)pixels;
    return XIAOTAI_OK;
}

int main(void)
{
    const xiaotai_live_display_t panel = {.width=320, .height=240, .strip_rows=16, .present=present};
    assert(xiaotai_live_ui_install(&panel) == XIAOTAI_OK);
    xiaotai_esp_app_start("test", NULL);
    return 0;
}
