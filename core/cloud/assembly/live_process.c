// SPDX-License-Identifier: MIT
/* Single foreground invocation. The generic live assembly owns network,
 * identity, binding, cloud and business startup. This main task owns the
 * presentation surface (including close), never a business session. */
#include "xiaotai/app_start.h"
#include "xiaotai/cloud_live.h"
#include "xiaotai/at.h"
#include "xiaotai/framework.h"
#include "live_surface_io.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"
#include "live_process.h"
#include "local.h"

static void (*uninstall_surface)(void);
static void (*close_surface)(void);
static bool interactive;

xiaotai_err_t xt_live_install_surface(const live_surface_io_t *io)
{
    if (!interactive) return XIAOTAI_OK;
    if (close_surface) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_ui_surface_t surface = {0};
    if (io->open(&surface)) return XIAOTAI_ERR_NOT_SUPPORTED;
    close_surface = io->close;
    const xiaotai_err_t err = io->install(&surface, io->generation, io->copy);
    if (!err) uninstall_surface = io->uninstall;
    return err;
}

/* The owner may be publishing the first view. Retry a busy snapshot
 * on the main task, outside framework callbacks. */
static xiaotai_err_t await_snapshot(void)
{
    const int64_t deadline = xiaotai_time_us() + 2000000;
    do {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
        xiaotai_err_t err = xiaotai_ui_snapshot(&s);
        if (!err && s.revision) return XIAOTAI_OK;
        if (err && err != XIAOTAI_ERR_BUSY) return err;
        xiaotai_delay_ms(2);
    } while (xiaotai_time_us() < deadline);
    return XIAOTAI_ERR_TIMEOUT;
}

static const xiaotai_live_foreground_t ui = {
    .layout = live_local_layout,
    .await_snapshot = await_snapshot,
    .tick = live_local_tick,
    .shutdown = live_local_shutdown,
};

int xiaotai_app_run_process(const xiaotai_app_process_t *hooks)
{
    if (!hooks || !hooks->station_close || (!hooks->probe && !hooks->foreground)) return 78;
    ui.layout(hooks->portrait);
    interactive = !hooks->probe && !hooks->offline;
    xiaotai_app_start(interactive ? hooks->url : NULL, NULL);
    int rc = xiaotai_live_start_last_error();
    if (!rc) rc = ui.await_snapshot();
    if (!rc && !hooks->probe) rc = hooks->foreground(hooks->context, ui.tick);
    ui.shutdown();
    /* No more UI ticks. Retire the installed surface before
     * closing provider resources, including after a failed start. */
    interactive = false;
    if (uninstall_surface) uninstall_surface();
    uninstall_surface = NULL;
    if (close_surface) close_surface();
    close_surface = NULL;
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    hooks->station_close();
    xiaotai_at_reset();
    return rc ? 75 : 0;
}

/* Compatibility for the existing terminal launcher until its entry path
 * can consume app_start.h directly. */
int xt_live_process(const xt_process_t *hooks)
{
    if (!hooks) return 78;
    return xiaotai_app_run_process(&(xiaotai_app_process_t){
        .url = hooks->url, .offline = hooks->offline, .probe = hooks->probe,
        .portrait = hooks->portrait, .foreground = hooks->foreground,
        .context = hooks->context, .station_close = hooks->station_close,
    });
}
