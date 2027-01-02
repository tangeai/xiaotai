// SPDX-License-Identifier: MIT
/* Exercise the real composition root, including builds with no presenter symbols. */
#undef NDEBUG
#include <assert.h>
#include "xiaotai/hal_live.h"
#include "xiaotai/ui_live.h"

#if XIAOTAI_LIVE_COMPANION
static xiaotai_hal_live_video_presenter_t offered, installed;
static xiaotai_err_t install_error;
static unsigned queries, installs;
#ifdef TEST_PRESENTER_START
static bool bound;
#endif

xiaotai_hal_live_video_presenter_t xiaotai_hal_live_video_presenter(void)
{
#ifdef TEST_PRESENTER_START
    assert(bound && !xiaotai_framework_active());
#endif
    ++queries;
    return offered;
}

xiaotai_err_t xiaotai_live_ui_companion_video_presenter_install(
    xiaotai_live_video_present_fn_t present, void *ctx)
{
    assert(present && present == offered.present_video_rect && ctx == offered.ctx);
    ++installs;
    if (install_error) return install_error;
    installed = offered;
    return XIAOTAI_OK;
}
#endif

#ifdef TEST_PRESENTER_START
#include "xiaotai/app_start.h"
#include "xiaotai/business_live.h"
#include "xiaotai/cloud_live.h"
#include "xiaotai/console_live.h"
#include "xiaotai/media_live.h"
#include "xiaotai/net_live.h"
#include "xiaotai/port/os.h"

static xiaotai_err_t result;
static unsigned starts;
static bool active, ui;

bool xiaotai_framework_active(void) { return active; }
int64_t xiaotai_time_us(void) { return 0; }
xiaotai_cloud_live_health_t xiaotai_cloud_live_health(void) { return (xiaotai_cloud_live_health_t){0}; }
xiaotai_live_boot_network_t xiaotai_net_live_boot_network(void) { return XIAOTAI_LIVE_BOOT_NET_NONE; }
xiaotai_err_t xiaotai_cloud_live_begin(const xiaotai_station_service_t *s) { (void)s; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_cloud_live_finish(xiaotai_err_t err) { result = err; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_cloud_live_reset(void) { return XIAOTAI_OK; }
xiaotai_err_t xiaotai_cloud_live_prepare(const xiaotai_cloud_live_input_t *input,
                                         xiaotai_module_t *identity, xiaotai_module_t *live)
{
    (void)input;
    identity->name = "identity";
    live->name = "live";
    return XIAOTAI_OK;
}

#if !TEST_HEADLESS
static xiaotai_err_t strip(uint16_t x, uint16_t y, uint16_t w, uint16_t h, const uint16_t *pixels)
{
    (void)x; (void)y; (void)w; (void)h; (void)pixels;
    return XIAOTAI_OK;
}
#endif

xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *needs, xiaotai_live_display_t *out)
{
    assert(!ui && !active);
    *needs = 0;
#if TEST_HEADLESS
    *out = (xiaotai_live_display_t){0};
#else
    *out = (xiaotai_live_display_t){.width = 320, .height = 240, .strip_rows = 4, .present = strip};
#endif
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out) { (void)out; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out) { (void)out; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot, const xiaotai_live_pump_t *pump)
{
    assert(ui && snapshot && pump);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_module(const char *url, xiaotai_module_t *out)
{
    (void)url;
    out->name = "net";
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display)
{
    assert(display && !ui && (display->present == NULL) == TEST_HEADLESS);
    ui = true;
    return XIAOTAI_OK;
}

void xiaotai_live_ui_reset(void) { assert(ui && !active); ui = false; }
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out) { out->name = "ui"; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out) { out->name = "console"; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_media_live_video_source_get(xiaotai_live_video_source_t *out)
{
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    assert(!source);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_framework_start(const xiaotai_framework_config_t *config)
{
    assert(ui && !active && config->application_count == 2U);
    ++starts;
    active = true;
    return XIAOTAI_OK;
}

#if XIAOTAI_LIVE_COMPANION
static unsigned cleanups, releases;

static int fill(void *ctx, const xiaotai_ui_surface_buffer_t *b, const xiaotai_ui_surface_rect_t *r, uint32_t color)
{
    (void)ctx; (void)b; (void)r; (void)color;
    return XIAOTAI_UI_SURFACE_OK;
}

xiaotai_err_t xiaotai_hal_live_accel_borrow(xiaotai_hal_live_accel_t *out)
{
    assert(ui && !out->ops.fill && !installed.present_video_rect);
    out->ops.fill = fill;
    return XIAOTAI_OK;
}

static void cleanup(void)
{
    assert(!active && bound && ui);
    bound = false;
    installed = (xiaotai_hal_live_video_presenter_t){0};
    ++cleanups;
}

xiaotai_err_t xiaotai_hal_live_accel_release(xiaotai_hal_live_accel_t *loan)
{
    assert(!active && !bound && !installed.present_video_rect && !installed.ctx);
    assert(cleanups == releases + 1 && loan->ops.fill == fill);
    *loan = (xiaotai_hal_live_accel_t){0};
    ++releases;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_companion_bind(const xiaotai_ui_surface_accel_t *ops, void *ctx,
                                             xiaotai_live_ui_provider_t *out)
{
    assert(ops->fill == fill && !ctx && !bound && queries == releases);
    bound = true;
    *out = (xiaotai_live_ui_provider_t){
        .options = {.version = XIAOTAI_LIVE_OPTIONS_VERSION, .size = sizeof(out->options),
                    .ui_app = xiaotai_live_ui_app},
        .cleanup = cleanup,
    };
    return XIAOTAI_OK;
}

static xiaotai_err_t present(void *ctx, const xiaotai_live_video_frame_t *src,
                             const xiaotai_ui_surface_rect_t *dst, uint16_t bg)
{
    (void)ctx; (void)src; (void)dst; (void)bg;
    return XIAOTAI_OK;
}
#endif

int main(void)
{
#if XIAOTAI_LIVE_COMPANION
    offered = (xiaotai_hal_live_video_presenter_t){present, &queries};
    install_error = XIAOTAI_ERR_NOT_FOUND;
    xiaotai_app_start(NULL, NULL);
    assert(result == install_error && !starts && !ui && installs == 1 && releases == 1);
    xiaotai_live_start_reset();
    install_error = XIAOTAI_OK;
    for (unsigned i = 0; i < 3; ++i) {
        offered = (xiaotai_hal_live_video_presenter_t){i == 1 ? NULL : present, i ? NULL : &queries};
        xiaotai_app_start(NULL, NULL);
        assert(!result && active && bound && queries == i + 2);
        assert(installed.present_video_rect == offered.present_video_rect && installed.ctx == offered.ctx);
        xiaotai_live_start_reset();
        assert(bound && ui);
        active = false;
        xiaotai_live_start_reset();
        assert(!ui && !bound && releases == i + 2);
    }
    assert(installs == 3);
#else
    xiaotai_app_start(NULL, NULL);
    assert(!result && active && starts == 1);
    active = false;
    xiaotai_live_start_reset();
    assert(!ui);
#endif
    return 0;
}
#endif
