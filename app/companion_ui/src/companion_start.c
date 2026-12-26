// SPDX-License-Identifier: MIT
#include "xiaotai/app_start.h"
#include "xiaotai/companion_ui.h"
#include "xiaotai/theme_lcd480.h"
#include "xiaotai/ui.h"
#include "../../status_panel/src/live_screen.h"

/* The live entry has populated the value tables by the time it asks for
 * the application. Only this application may poll and present. */
static xiaotai_err_t companion_app(xiaotai_application_t *out)
{
    xiaotai_live_display_t display;
    xiaotai_live_video_source_t video;
    if (!xiaotai_live_ui_installed(&display)) return XIAOTAI_ERR_INVALID_STATE;
    const bool has_video = xiaotai_live_video_ui_installed(&video);
    xiaotai_err_t err = xiaotai_companion_ui_install(&display, has_video ? &video : NULL);
    if (err != XIAOTAI_OK) return err;
    return xiaotai_companion_ui_app(out);
}

void xiaotai_companion_start(const char *url)
{
    static const xiaotai_module_t engine = {
        .name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start,
    };
    static const xiaotai_module_t theme = {.name = "lcd480", .init = xiaotai_engine_theme_lcd480_init};
    static const xiaotai_module_t *const modules[] = {&engine, &theme};
    const xiaotai_live_options_t options = {
        .version = XIAOTAI_LIVE_OPTIONS_VERSION, .size = sizeof(options),
        .ui_app = companion_app, .modules = modules, .module_count = sizeof(modules) / sizeof(modules[0]),
    };
    if (xiaotai_live_options_install(&options) != XIAOTAI_OK) return;
    xiaotai_app_start(url, NULL);
    if (!xiaotai_framework_active()) xiaotai_companion_ui_uninstall();
}
