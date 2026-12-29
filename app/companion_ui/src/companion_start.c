// SPDX-License-Identifier: MIT
#include "companion_ui_internal.h"
#if XIAOTAI_UI_LVGL
#include "xiaotai/theme_compact.h"
#include "xiaotai/theme_lcd320.h"
#include "xiaotai/theme_lcd480.h"
#endif
#include "xiaotai/ui.h"
#include "xiaotai/ui_live.h"

/* Serialized with panel install and framework startup on the glue task. */
static enum { UNBOUND, BOUND, FACTORY_CALLED } binding;

static xiaotai_err_t companion_app(xiaotai_application_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (binding != BOUND || !companion_live_installed() || xiaotai_framework_active())
        return XIAOTAI_ERR_INVALID_STATE;
    binding = FACTORY_CALLED;
    return xiaotai_companion_ui_app(out);
}

static void cleanup(void)
{
    if (binding == UNBOUND || xiaotai_framework_active()) return;
    xiaotai_companion_ui_uninstall();
    binding = UNBOUND;
}

static xiaotai_err_t theme_init(void)
{
#if XIAOTAI_UI_LVGL
    /* Keep the common LCD home on this portrait profile without the large
     * theme's full-frame background. Other upright panels keep compact. */
    xiaotai_live_display_t panel;
    const bool portrait = xiaotai_live_ui_installed(&panel) && panel.poll &&
                          companion_portrait_home(panel.width, panel.height);
    xiaotai_err_t err = xiaotai_engine_theme_lcd320_init();
    if (err == XIAOTAI_OK) err = xiaotai_engine_theme_lcd480_init();
    if (err == XIAOTAI_OK && !portrait) err = xiaotai_engine_theme_compact_init();
    return err;
#else
    return XIAOTAI_OK;
#endif
}

xiaotai_err_t xiaotai_live_ui_companion_bind(
    const xiaotai_ui_surface_accel_t *accel, void *accel_ctx, xiaotai_live_ui_provider_t *out)
{
    if (!out || (accel_ctx && (!accel || (!accel->fill && !accel->blit)))) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_live_display_t display;
    if (xiaotai_framework_active() || binding != UNBOUND || companion_live_installed() ||
        !xiaotai_live_ui_installed(&display)) return XIAOTAI_ERR_INVALID_STATE;
    if (!display.present) return XIAOTAI_ERR_NOT_SUPPORTED;
#if COMPANION_VIDEO
    xiaotai_live_video_source_t video;
    const bool has_video = xiaotai_live_video_ui_installed(&video);
    const xiaotai_err_t err = companion_ui_install(&display, has_video ? &video : NULL, accel, accel_ctx);
#else
    const xiaotai_err_t err = companion_ui_install(&display, NULL, accel, accel_ctx);
#endif
    if (err) return err;

    static const xiaotai_module_t engine = {
        .name = "ui", .init = xiaotai_engine_ui_init, .start = xiaotai_engine_ui_start,
    };
    static const xiaotai_module_t theme = {.name = "lcd_themes", .init = theme_init};
    static const xiaotai_module_t *const modules[] = {&engine, &theme};
    binding = BOUND;
    *out = (xiaotai_live_ui_provider_t){
        .options = {
            .version = XIAOTAI_LIVE_OPTIONS_VERSION, .size = sizeof(out->options),
            .ui_app = companion_app, .modules = modules, .module_count = sizeof(modules) / sizeof(modules[0]),
        },
        .cleanup = cleanup,
    };
    return XIAOTAI_OK;
}
