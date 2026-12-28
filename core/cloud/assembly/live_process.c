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
#include "local.h"

static void (*uninstall_surface)(void);
static void (*close_surface)(void);
static bool interactive;
static bool attempted;

bool cloud_surface_held(void) { return close_surface != NULL; }

xiaotai_err_t xiaotai_cloud_live_surface(const xiaotai_cloud_live_surface_t *io)
{
    if (!io || !io->open || !io->install || !io->uninstall || !io->close ||
        (!io->generation != !io->copy)) return XIAOTAI_ERR_INVALID_ARG;
    if (!interactive) return XIAOTAI_OK;
    if (attempted || !cloud_surface_window() || xiaotai_framework_active()) return XIAOTAI_ERR_INVALID_STATE;
    attempted = true;
    xiaotai_ui_surface_t surface = {0};
    if (io->open(&surface)) return XIAOTAI_ERR_NOT_SUPPORTED;
    close_surface = io->close;
    const xiaotai_err_t err = io->install(&surface, io->generation, io->copy);
    if (!err) uninstall_surface = io->uninstall;
    return err;
}

/* A timed-out job can still be queued. The single foreground invocation
 * joins the owner in framework_reset before reclaiming its signal. */
static xiaotai_signal_t published;
static bool waiting;

static void owner_turn(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&published);
}

/* Let any in-progress publication finish on the owner before retrying
 * the nonblocking snapshot on the foreground task. */
static xiaotai_err_t await_snapshot(void)
{
    const int64_t deadline = xiaotai_time_us() + 2000000;
    bool retried = false;
    do {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
        xiaotai_err_t err = xiaotai_ui_snapshot(&s);
        if (!err && s.revision) return XIAOTAI_OK;
        if (err && err != XIAOTAI_ERR_BUSY) return err;
        if (!waiting) {
            err = xiaotai_signal_init(&published);
            if (err) return err;
            waiting = true;
        }
        /* A turn can finish before the first revision exists. Pace further
         * requests without extending the foreground startup deadline. */
        if (retried) {
            const int64_t remaining = deadline - xiaotai_time_us();
            if (remaining <= 0) break;
            (void)xiaotai_signal_take(&published, remaining < 2000 ? 1U : 2U);
            if (xiaotai_time_us() >= deadline) break;
        }
        retried = true;
        err = xiaotai_run(owner_turn, NULL);
        if (err && err != XIAOTAI_ERR_NO_MEM) return err;
        const int64_t left = deadline - xiaotai_time_us();
        if (left <= 0) break;
        uint32_t ms = (uint32_t)((left + 999) / 1000);
        if (err && ms > 10) ms = 10; /* no owner queue space notification */
        if (!xiaotai_signal_take(&published, ms) && !err) break;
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
    if (uninstall_surface) uninstall_surface();
    uninstall_surface = NULL;
    if (close_surface) close_surface();
    close_surface = NULL;
    attempted = false;
    interactive = false;
    xiaotai_framework_reset();
    if (waiting) xiaotai_signal_deinit(&published);
    waiting = false;
    xiaotai_live_start_reset();
    hooks->station_close();
    xiaotai_at_reset();
    return rc ? 75 : 0;
}
