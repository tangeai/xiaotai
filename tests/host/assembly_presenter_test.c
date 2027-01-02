// SPDX-License-Identifier: MIT
/* Exercise the real composition root, including builds with no presenter symbols. */
#include "support/host_check.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/ui_live.h"

#if XIAOTAI_LIVE_COMPANION && !XIAOTAI_LIVE_HEADLESS_KEY
static xiaotai_hal_live_video_presenter_t offered, installed;
static xiaotai_err_t install_error;
static unsigned queries, installs;
#ifdef TEST_PRESENTER_START
static bool bound;
#endif

xiaotai_hal_live_video_presenter_t xiaotai_hal_live_video_presenter(void)
{
#ifdef TEST_PRESENTER_START
    ASSERT_HOST(bound && !xiaotai_framework_active());
#endif
    ++queries;
    return offered;
}

xiaotai_err_t xiaotai_live_ui_companion_video_presenter_install(
    xiaotai_live_video_present_fn_t present, void *ctx)
{
    ASSERT_HOST(present && present == offered.present_video_rect && ctx == offered.ctx);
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

xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *needs, xiaotai_live_display_t *out)
{
    ASSERT_HOST(!ui && !active);
    *needs = 0;
    *out = (xiaotai_live_display_t){0};
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out) { (void)out; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out) { (void)out; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot, const xiaotai_live_pump_t *pump)
{
    ASSERT_HOST(ui && snapshot && pump);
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
    ASSERT_HOST(display && !ui);
    ui = true;
    return XIAOTAI_OK;
}

void xiaotai_live_ui_reset(void) { ASSERT_HOST(ui && !active); ui = false; }
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out) { out->name = "ui"; return XIAOTAI_OK; }
#if !XIAOTAI_LIVE_HEADLESS_KEY
xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out) { out->name = "console"; return XIAOTAI_OK; }
xiaotai_err_t xiaotai_media_live_video_source_get(xiaotai_live_video_source_t *out)
{
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source)
{
    ASSERT_HOST(!source);
    return XIAOTAI_OK;
}
#endif

xiaotai_err_t xiaotai_framework_start(const xiaotai_framework_config_t *config)
{
    ASSERT_HOST(ui && !active && config->application_count == (XIAOTAI_LIVE_HEADLESS_KEY ? 1U : 2U));
    ++starts;
    active = true;
    return XIAOTAI_OK;
}

#if XIAOTAI_LIVE_COMPANION && !XIAOTAI_LIVE_HEADLESS_KEY
static unsigned cleanups, releases;

static int fill(void *ctx, const xiaotai_ui_surface_buffer_t *b, const xiaotai_ui_surface_rect_t *r, uint32_t color)
{
    (void)ctx; (void)b; (void)r; (void)color;
    return XIAOTAI_UI_SURFACE_OK;
}

xiaotai_err_t xiaotai_hal_live_accel_borrow(xiaotai_hal_live_accel_t *out)
{
    ASSERT_HOST(ui && !out->ops.fill && !installed.present_video_rect);
    out->ops.fill = fill;
    return XIAOTAI_OK;
}

static void cleanup(void)
{
    ASSERT_HOST(!active && bound && ui);
    bound = false;
    installed = (xiaotai_hal_live_video_presenter_t){0};
    ++cleanups;
}

xiaotai_err_t xiaotai_hal_live_accel_release(xiaotai_hal_live_accel_t *loan)
{
    ASSERT_HOST(!active && !bound && !installed.present_video_rect && !installed.ctx);
    ASSERT_HOST(cleanups == releases + 1 && loan->ops.fill == fill);
    *loan = (xiaotai_hal_live_accel_t){0};
    ++releases;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_live_ui_companion_bind(const xiaotai_ui_surface_accel_t *ops, void *ctx,
                                             xiaotai_live_ui_provider_t *out)
{
    ASSERT_HOST(ops->fill == fill && !ctx && !bound && queries == releases);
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
#if XIAOTAI_LIVE_COMPANION && !XIAOTAI_LIVE_HEADLESS_KEY
    offered = (xiaotai_hal_live_video_presenter_t){present, &queries};
    install_error = XIAOTAI_ERR_NOT_FOUND;
    xiaotai_app_start(NULL, NULL);
    ASSERT_HOST(result == install_error && !starts && !ui && installs == 1 && releases == 1);
    xiaotai_live_start_reset();
    install_error = XIAOTAI_OK;
    for (unsigned i = 0; i < 3; ++i) {
        offered = (xiaotai_hal_live_video_presenter_t){i == 1 ? NULL : present, i ? NULL : &queries};
        xiaotai_app_start(NULL, NULL);
        ASSERT_HOST(!result && active && bound && queries == i + 2);
        ASSERT_HOST(installed.present_video_rect == offered.present_video_rect && installed.ctx == offered.ctx);
        xiaotai_live_start_reset();
        ASSERT_HOST(bound && ui);
        active = false;
        xiaotai_live_start_reset();
        ASSERT_HOST(!ui && !bound && releases == i + 2);
    }
    ASSERT_HOST(installs == 3);
#else
    xiaotai_app_start(NULL, NULL);
    ASSERT_HOST(!result && active && starts == 1);
    active = false;
    xiaotai_live_start_reset();
    ASSERT_HOST(!ui);
#endif
    return 0;
}
#endif
