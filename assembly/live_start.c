// SPDX-License-Identifier: MIT
/* Composition root. Retain borrowed framework tables until framework reset. */
#include <string.h>
#include "live_options.h"
#include "xiaotai/app_start.h"
#include "xiaotai/business_live.h"
#include "xiaotai/cloud_live.h"
#ifndef XIAOTAI_LIVE_HEADLESS_KEY
#define XIAOTAI_LIVE_HEADLESS_KEY 0
#endif
#if !XIAOTAI_LIVE_HEADLESS_KEY
#include "xiaotai/console_live.h"
#endif
#include "xiaotai/hal_live.h"
#include "xiaotai/media_live.h"
#include "xiaotai/net_live.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_live.h"

xiaotai_app_ota_health_t xiaotai_app_ota_health(void)
{
    const xiaotai_cloud_live_health_t health = xiaotai_cloud_live_health();
    if (health.startup == XIAOTAI_CLOUD_LIVE_FAILED) return XIAOTAI_APP_OTA_START_FAILED;
    if (health.startup != XIAOTAI_CLOUD_LIVE_STARTED ||
        (health.binding != XIAOTAI_CLOUD_LIVE_BOUND && health.binding != XIAOTAI_CLOUD_LIVE_UNBOUND))
        return XIAOTAI_APP_OTA_PENDING;

    /* A missing primary record is not a final answer. The network worker
     * can still select an automatic fallback after the module init phase. */
    switch (xiaotai_net_live_boot_network()) {
    case XIAOTAI_LIVE_BOOT_NET_SAVED:
    case XIAOTAI_LIVE_BOOT_NET_LAUNCHER:
    case XIAOTAI_LIVE_BOOT_NET_IMPORTED:
        if (health.binding == XIAOTAI_CLOUD_LIVE_BOUND)
            return health.profile_accepted == 1 ? XIAOTAI_APP_OTA_READY : XIAOTAI_APP_OTA_PENDING;
        break;
    case XIAOTAI_LIVE_BOOT_NET_NONE:
        break;
    default:
        return XIAOTAI_APP_OTA_PENDING;
    }
    return xiaotai_time_us() >= 10000000LL ? XIAOTAI_APP_OTA_READY : XIAOTAI_APP_OTA_PENDING;
}

/* Static lifetime descriptors and tables required by xiaotai_framework_start(). */
static xiaotai_module_t s_identity_mod;
static xiaotai_module_t s_net_mod;
static xiaotai_module_t s_live_mod;
enum { LIVE_BUILTIN_COUNT = 3 };
_Static_assert(XIAOTAI_FRAMEWORK_MAX_MODULES >= LIVE_BUILTIN_COUNT, "live modules exceed capacity");
static const xiaotai_module_t *s_modules[XIAOTAI_FRAMEWORK_MAX_MODULES];
static xiaotai_live_options_t s_options;
static bool s_start_called;
static bool s_ui_bound;
#if !XIAOTAI_LIVE_HEADLESS_KEY && defined(XIAOTAI_LIVE_COMPANION) && XIAOTAI_LIVE_COMPANION
static xiaotai_hal_live_accel_t s_accel;
static void (*s_cleanup)(void);
#endif
static xiaotai_application_t s_ui_app;
#if XIAOTAI_LIVE_HEADLESS_KEY
enum { LIVE_APP_COUNT = 1 };
#else
static xiaotai_application_t s_console_app;
enum { LIVE_APP_COUNT = 2 };
#endif
static const xiaotai_application_t *s_applications[LIVE_APP_COUNT];

static bool module_conflicts(const xiaotai_module_t *module,
                             const xiaotai_module_t *const *modules, size_t count)
{
    const char *name = module->name;
    if (!name || !*name || !strcmp(name, "identity") || !strcmp(name, "live")) return true;
    for (size_t i = 0; i < count; ++i) {
        if (module == modules[i] || !strcmp(name, modules[i]->name)) return true;
    }
    return false;
}

static xiaotai_err_t select_options(const xiaotai_live_options_t *options)
{
    xiaotai_live_options_t resolved;
    const xiaotai_err_t err = live_options_resolve(options, &resolved);
    if (err) return err;
    if (resolved.module_count > XIAOTAI_FRAMEWORK_MAX_MODULES - LIVE_BUILTIN_COUNT) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    /* Reserve the default network name and check the actual provider at startup. */
    for (size_t i = 0; i < resolved.module_count; ++i) {
        const xiaotai_module_t *module = resolved.modules[i];
        if (!strcmp(module->name, "net") || module_conflicts(module, resolved.modules, i)) {
            return XIAOTAI_ERR_INVALID_ARG;
        }
    }
    s_options = resolved;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_options_install(const xiaotai_live_options_t *options)
{
    if (s_start_called || s_options.ui_app || xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    return select_options(options);
}

#if !XIAOTAI_LIVE_HEADLESS_KEY && defined(XIAOTAI_LIVE_COMPANION) && XIAOTAI_LIVE_COMPANION
static xiaotai_err_t release_accel(void)
{
    if (!s_accel.ops.fill && !s_accel.ops.blit) return XIAOTAI_OK;
    return xiaotai_hal_live_accel_release(&s_accel);
}

static xiaotai_err_t select_companion(void)
{
    xiaotai_err_t err = xiaotai_hal_live_accel_borrow(&s_accel);
    if (err && err != XIAOTAI_ERR_NOT_SUPPORTED) return err;

    xiaotai_live_ui_provider_t provider = {0};
    err = xiaotai_live_ui_companion_bind(&s_accel.ops, s_accel.ctx, &provider);
    if (err == XIAOTAI_ERR_NOT_SUPPORTED || err == XIAOTAI_ERR_INVALID_SIZE || err == XIAOTAI_ERR_NO_MEM) {
        err = release_accel();
        return err ? err : select_options(NULL);
    }
    if (err) return err;
    s_cleanup = provider.cleanup;
    if (!s_cleanup || !provider.options.ui_app) return XIAOTAI_ERR_INVALID_ARG;
    err = select_options(&provider.options);
    if (err) return err;

    const xiaotai_hal_live_video_presenter_t presenter = xiaotai_hal_live_video_presenter();
    if (!presenter.present_video_rect) return XIAOTAI_OK;
    /* On failure release_assembly drains the provider before returning the loan. */
    return xiaotai_live_ui_companion_video_presenter_install(presenter.present_video_rect, presenter.ctx);
}
#endif

/* Stop callbacks before invalidating any table or provider context. */
static bool release_assembly(void)
{
    if (xiaotai_framework_active()) return false;
#if !XIAOTAI_LIVE_HEADLESS_KEY && defined(XIAOTAI_LIVE_COMPANION) && XIAOTAI_LIVE_COMPANION
    if (s_cleanup) {
        s_cleanup();
        s_cleanup = NULL;
    }
    if (release_accel()) return false;
#endif
    if (s_ui_bound) {
        xiaotai_live_ui_reset();
        s_ui_bound = false;
    }
    for (size_t i = LIVE_APP_COUNT; i > 0; --i) s_applications[i - 1] = NULL;
#if !XIAOTAI_LIVE_HEADLESS_KEY
    s_console_app = (xiaotai_application_t){.name = NULL};
#endif
    s_ui_app = (xiaotai_application_t){.name = NULL};
    for (size_t i = LIVE_BUILTIN_COUNT + s_options.module_count; i > 0; --i) {
        s_modules[i - 1] = NULL;
    }
    s_live_mod = (xiaotai_module_t){.name = NULL};
    s_net_mod = (xiaotai_module_t){.name = NULL};
    s_identity_mod = (xiaotai_module_t){.name = NULL};
    s_options = (xiaotai_live_options_t){.version = 0};
    return true;
}

void xiaotai_live_start_reset(void)
{
    if (xiaotai_cloud_live_reset() == XIAOTAI_ERR_INVALID_STATE) return;
    if (release_assembly()) s_start_called = false;
}

static xiaotai_err_t start_application(const char *url, void (*boot)(void))
{
    /* Step 1: Run optional board boot hook once before HAL initialization. */
    if (boot) boot();

    /* Step 2: Prepare board HAL capabilities and handle-less display/input callbacks. */
    uint32_t available_needs = 0U;
    xiaotai_live_display_t display = {.width = 0};
    xiaotai_err_t err = xiaotai_hal_live_prepare(&available_needs, &display);
    if (err) return err;

    /* Step 3: Acquire generation-scoped L4a media frame pump callbacks. */
    xiaotai_live_pump_t pump = {.start = NULL};
    err = xiaotai_net_live_pump_get(&pump);
    if (err) return err;

    /* Step 4: Install display/input value callbacks into the selected L1 provider. */
    err = xiaotai_live_ui_install(&display);
    if (err) return err;
    s_ui_bound = true;

#if !XIAOTAI_LIVE_HEADLESS_KEY
    /* Step 4b: Wire borrowed live video frame source from L4b into L1 UI before framework start. */
    xiaotai_live_video_source_t video_source = {.ctx = NULL};
    err = xiaotai_media_live_video_source_get(&video_source);
    const bool has_video = err == XIAOTAI_OK;
    if (err != XIAOTAI_ERR_NOT_SUPPORTED && err) return err;
    err = xiaotai_live_video_ui_install(has_video ? &video_source : NULL);
    if (err) return err;
#endif
    /* Respect an explicit selection installed before startup. */
    if (!s_options.ui_app) {
#if !XIAOTAI_LIVE_HEADLESS_KEY && defined(XIAOTAI_LIVE_COMPANION) && XIAOTAI_LIVE_COMPANION
        err = select_companion();
#else
        err = select_options(NULL);
#endif
        if (err) return err;
    }

#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
    const xiaotai_cloud_live_surface_t io = {
        .open = xiaotai_live_surface_open,
        .install = xiaotai_live_ui_surface_install,
        .uninstall = xiaotai_live_ui_surface_uninstall,
        .close = xiaotai_live_surface_close,
        .generation = xiaotai_live_business_video_generation,
        .copy = xiaotai_media_live_video_copy,
    };
    err = xiaotai_cloud_live_surface(&io);
    if (err) return err;
#endif

    /* Step 5: Install L4a network snapshot and media pump callbacks into L2 business. */
    err = xiaotai_live_business_install(xiaotai_net_live_snapshot, &pump);
    if (err) return err;

    /* Step 6: Assemble static module/application descriptors and start framework. */
    xiaotai_module_t net_mod = {.name = NULL};
    err = xiaotai_net_live_module(url, &net_mod);
    if (err == XIAOTAI_OK && module_conflicts(&net_mod, s_options.modules, s_options.module_count)) {
        err = XIAOTAI_ERR_INVALID_ARG;
    }
    if (err) return err;

    xiaotai_application_t ui_app = {.name = NULL};
    err = s_options.ui_app(&ui_app);
    if (err == XIAOTAI_OK && (!ui_app.name || !ui_app.name[0])) err = XIAOTAI_ERR_INVALID_ARG;
    if (err) return err;

#if !XIAOTAI_LIVE_HEADLESS_KEY
    xiaotai_application_t console_app = {.name = NULL};
    err = xiaotai_live_console_app(&console_app);
    if (err == XIAOTAI_OK && (!console_app.name || !*console_app.name ||
                              !strcmp(ui_app.name, console_app.name))) {
        err = XIAOTAI_ERR_INVALID_ARG;
    }
    if (err) return err;
#endif

    xiaotai_cloud_live_input_t input = {.available_needs = available_needs};
    if (url) {
        size_t n = strnlen(url, sizeof input.url);
        if (n == sizeof input.url) return XIAOTAI_ERR_INVALID_SIZE;
        memcpy(input.url, url, n + 1);
    }
    err = xiaotai_cloud_live_prepare(&input, &s_identity_mod, &s_live_mod);
    if (err) return err;
    s_net_mod = net_mod;
    s_modules[0] = &s_identity_mod;
    s_modules[1] = &s_net_mod;
    s_modules[2] = &s_live_mod;
    for (size_t i = 0; i < s_options.module_count; ++i) {
        s_modules[LIVE_BUILTIN_COUNT + i] = s_options.modules[i];
    }

    s_ui_app = ui_app;
    s_applications[0] = &s_ui_app;
#if !XIAOTAI_LIVE_HEADLESS_KEY
    s_console_app = console_app;
    s_applications[1] = &s_console_app;
#endif

    const xiaotai_framework_config_t fw_cfg = {
        .modules = s_modules,
        .module_count = LIVE_BUILTIN_COUNT + s_options.module_count,
        .applications = s_applications,
        .application_count = LIVE_APP_COUNT,
        .available_needs = available_needs,
        .reserve_owner_terminal = true,
    };
    return xiaotai_framework_start(&fw_cfg);
}

void xiaotai_app_start(const char *url, void (*boot)(void))
{
    const xiaotai_station_service_t *defaults = NULL;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    defaults = &(xiaotai_station_service_t){
        .profiles = xiaotai_net_live_profiles,
        .row = xiaotai_net_live_profile_row,
        .submit = xiaotai_net_live_profile_submit,
        .retry = xiaotai_net_live_retry,
    };
#endif
    if (xiaotai_cloud_live_begin(defaults)) return;
    s_start_called = true;
    /* A previous run may still own a UI binding until its final reset. */
    if (s_ui_bound) {
        (void)xiaotai_cloud_live_finish(XIAOTAI_ERR_INVALID_STATE);
        return;
    }
    const xiaotai_err_t result = start_application(url, boot);
    (void)xiaotai_cloud_live_finish(result);
#if !defined(XIAOTAI_LIVE_SURFACE_IO) || !XIAOTAI_LIVE_SURFACE_IO
    /* Process builds defer rollback until foreground shutdown, surface
     * uninstall and close, then framework reset and live_start_reset. */
    if (result) (void)release_assembly();
#endif
}
