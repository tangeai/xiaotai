// SPDX-License-Identifier: MIT
#include "companion_ui_internal.h"
#include "../../ui_themes/ai_start_notice.h"
#include "xiaotai/ui.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/ui_theme.h"

#ifndef XIAOTAI_UI_THEME_LCD320
#define XIAOTAI_UI_THEME_LCD320 1
#endif
#ifndef XIAOTAI_UI_THEME_LCD480
#define XIAOTAI_UI_THEME_LCD480 1
#endif
#ifndef XIAOTAI_UI_THEME_COMPACT
#define XIAOTAI_UI_THEME_COMPACT 1
#endif
#ifndef XIAOTAI_UI_THEME_DUAL_EYE
#define XIAOTAI_UI_THEME_DUAL_EYE 1
#endif

#if XIAOTAI_UI_LVGL && XIAOTAI_UI_THEME_COMPACT
#include "xiaotai/theme_compact.h"
#endif
#if XIAOTAI_UI_LVGL && XIAOTAI_UI_THEME_LCD320
#include "xiaotai/theme_lcd320.h"
#endif
#if XIAOTAI_UI_LVGL && XIAOTAI_UI_THEME_LCD480
#include "xiaotai/theme_lcd480.h"
#endif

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

#if XIAOTAI_UI_LVGL && XIAOTAI_UI_THEME_DUAL_EYE
/* Compiled into this provider. No new component API or include path. */
extern const xiaotai_theme_t xiaotai_theme_dual_eye;
typedef struct {
    const char *left, *right;
} dual_eye_labels_t;

/* Keep the companion's main-key gestures and page IDs out of the renderer. */
static dual_eye_labels_t eye_labels(xiaotai_view_t *v)
{
    const char *id = v->id ? v->id : "";
    if (v->kind == XIAOTAI_VIEW_CALL) {
        /* Only the local scene copy changes. Use the theme's two bounded
         * notice labels instead of its call header and hangup gestures. */
        if (!strcmp(id, "live.view")) {
            v->kind = XIAOTAI_VIEW_NOTICE;
            return (dual_eye_labels_t){"Live view", v->timer_mode ? "Streaming" : "Connecting"};
        }
        if (v->emotion && !strcmp(v->emotion, XIAOTAI_EMOTION_RINGING))
            return (dual_eye_labels_t){"Key: answer", "Hold: reject"};
        return (dual_eye_labels_t){"Key: end", "Vol - / +"};
    }
    if (!strcmp(id, "net.fault")) return (dual_eye_labels_t){"Network", "Check Wi-Fi"};
    if (!strcmp(id, "setup.progress")) return (dual_eye_labels_t){"Wi-Fi setup", "Please wait"};
    if (!strcmp(id, "setup.notice")) return (dual_eye_labels_t){"Wi-Fi setup", "Check phone"};
    if (!strcmp(id, "startup")) return (dual_eye_labels_t){"Starting", "Please wait"};
    if (!strcmp(id, "bind.confirm")) return (dual_eye_labels_t){"Pair device", "Key: confirm"};
    if (!strcmp(id, "bind.cancelled")) return (dual_eye_labels_t){"Cancelled", "Key: retry"};
    if (!strcmp(id, "bind.failed")) return (dual_eye_labels_t){"Pair failed", "Try again"};
    if (!strcmp(id, "bind.saving")) return (dual_eye_labels_t){"Pair device", "Saving"};
    return (dual_eye_labels_t){0};
}

static void render_eyes(void *state, const xiaotai_ui_scene_t *scene)
{
    if (!state || !scene) return;
    xiaotai_ui_scene_t adapted = *scene;
    xiaotai_view_t *v = adapted.overlay.present ? &adapted.overlay.view : &adapted.page.view;
#if XIAOTAI_FEATURE_AI_TALK
    /* Adapt just this frame. The theme copies both labels into its bounded pair. */
    if (!adapted.overlay.present && v->kind == XIAOTAI_VIEW_HOME && scene->toast.present &&
        scene->toast.view.id && !strcmp(scene->toast.view.id, COMP_AI_NOTICE_ID)) {
        *v = scene->toast.view;
        v->title = AI_START_NOTICE_TITLE;
    }
#endif
    const dual_eye_labels_t labels = eye_labels(v);
    if (labels.left) v->title = labels.left;
    if (labels.right) v->text = labels.right;
    xiaotai_theme_dual_eye.render(state, &adapted);
}

static xiaotai_err_t register_eyes(void)
{
    static xiaotai_theme_t theme;
    theme = xiaotai_theme_dual_eye;
    theme.render = render_eyes;
    /* Preserve the provider's render stack budget independently of the LCD kit. */
    theme.stack_bytes = 16U * 1024U;
    return xiaotai_ui_theme_register(&theme);
}
#endif

static xiaotai_err_t theme_init(void)
{
    xiaotai_err_t err = XIAOTAI_OK;
#if XIAOTAI_UI_LVGL
#if XIAOTAI_UI_THEME_COMPACT || XIAOTAI_UI_THEME_DUAL_EYE
    xiaotai_live_display_t panel;
    const bool installed = xiaotai_live_ui_installed(&panel);
#endif
#if XIAOTAI_UI_THEME_DUAL_EYE
    const bool eyes = installed && panel.width == 320 && panel.height == 160;
    /* A constrained registry need not hold unrelated layouts. The theme's
     * match still checks the actual surface flags, including touch. */
    if (eyes && XIAOTAI_UI_THEMES_MAX < 5) return register_eyes();
#endif
#if XIAOTAI_UI_THEME_LCD320
    err = xiaotai_engine_theme_lcd320_init();
#endif
#if XIAOTAI_UI_THEME_LCD480
    if (err == XIAOTAI_OK) err = xiaotai_engine_theme_lcd480_init();
#endif
#if XIAOTAI_UI_THEME_COMPACT
    /* Prefer the common LCD home on this portrait profile when available. */
    const bool portrait = XIAOTAI_UI_THEME_LCD320 && installed && panel.poll &&
                          companion_portrait_home(panel.width, panel.height);
    if (err == XIAOTAI_OK && !portrait) err = xiaotai_engine_theme_compact_init();
#endif
#if XIAOTAI_UI_THEME_DUAL_EYE
    if (err == XIAOTAI_OK && eyes) err = register_eyes();
#endif
#if XIAOTAI_ENABLE_LUA_UI
    if (err == XIAOTAI_OK) err = companion_lua_host_register_template();
#endif
#endif
    return err;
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
