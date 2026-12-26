// SPDX-License-Identifier: MIT
#include "xiaotai/app_start.h"
#include "companion_ui_internal.h"
#include "xiaotai/port/log.h"
#ifdef COMPANION_LCD320
#include "xiaotai/theme_lcd320.h"
#define COMPANION_THEME XIAOTAI_THEME_LCD320_NAME
#define COMPANION_THEME_INIT xiaotai_engine_theme_lcd320_init
#else
#include "xiaotai/theme_lcd480.h"
#define COMPANION_THEME XIAOTAI_THEME_LCD480_NAME
#define COMPANION_THEME_INIT xiaotai_engine_theme_lcd480_init
#endif
#include "xiaotai/ui.h"
#include "../../status_panel/src/live_screen.h"

/* The live entry has populated the value tables by the time it asks for
 * the application. Only this application may poll and present. */
static xiaotai_err_t companion_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_live_display_t display;
    xiaotai_live_video_source_t video;
    if (!xiaotai_live_ui_installed(&display)) return XIAOTAI_ERR_INVALID_STATE;
    if (!display.present) return xiaotai_live_ui_app(out);
    const bool has_video = xiaotai_live_video_ui_installed(&video);
    const xiaotai_err_t err = xiaotai_companion_ui_install(&display, has_video ? &video : NULL);
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGW(COMPANION_TAG, "display install failed (%d), using status panel", (int)err);
        return xiaotai_live_ui_app(out);
    }
    return xiaotai_companion_ui_app(out);
}

/* The options retain the same modules even when the factory selects the panel.
 * A fallback must not allocate a renderer or register a second input path. */
static xiaotai_err_t engine_init(void)
{
    return companion_live_installed() ? xiaotai_engine_ui_init() : XIAOTAI_OK;
}

static void engine_start(void)
{
    if (companion_live_installed()) xiaotai_engine_ui_start();
}

static xiaotai_err_t theme_init(void)
{
    return companion_live_installed() ? COMPANION_THEME_INIT() : XIAOTAI_OK;
}

void xiaotai_esp_app_start(const char *url, void (*boot)(void))
{
    static const xiaotai_module_t engine = {
        .name = "ui", .init = engine_init, .start = engine_start,
    };
    static const xiaotai_module_t theme = {.name = COMPANION_THEME, .init = theme_init};
    static const xiaotai_module_t *const modules[] = {&engine, &theme};
    const xiaotai_live_options_t options = {
        .version = XIAOTAI_LIVE_OPTIONS_VERSION, .size = sizeof(options),
        .ui_app = companion_app, .modules = modules, .module_count = sizeof(modules) / sizeof(modules[0]),
    };
    const xiaotai_err_t err = xiaotai_live_options_install(&options);
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGW(COMPANION_TAG, "options rejected (%d), keeping current startup selection", (int)err);
    }
    xiaotai_app_start(url, boot);
    if (!xiaotai_framework_active()) xiaotai_companion_ui_uninstall();
}
