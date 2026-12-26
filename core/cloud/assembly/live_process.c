// SPDX-License-Identifier: MIT
/* Single foreground invocation. The generic live assembly owns network,
 * identity, binding, cloud and business startup. This main task owns the
 * presentation surface (including close), never a business session. */
#include "live_start.h"
#include "xiaotai/at.h"
#include "xiaotai/framework.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/port/os.h"
#include "xiaotai/ui_contract.h"
#include "live_process.h"
#include "local.h"

static bool present;
static bool interactive;

xiaotai_err_t xt_live_install_surface(void)
{
    if (!interactive) return XIAOTAI_OK;
    xiaotai_ui_surface_t surface = {0};
    if (xiaotai_live_surface_open(&surface)) return XIAOTAI_ERR_NOT_SUPPORTED;
    present = true;
    return xiaotai_live_ui_surface_install(&surface, xiaotai_live_business_video_generation,
                                            xiaotai_media_live_video_copy);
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

int xt_live_process(const xt_process_t *hooks)
{
    if (!hooks || !hooks->station_close || (!hooks->probe && !hooks->foreground)) return 78;
    live_local_layout(hooks->portrait);
    interactive = !hooks->probe && !hooks->offline;
    xiaotai_app_start(interactive ? hooks->url : NULL, NULL);
    int rc = xiaotai_live_start_last_error();
    if (!rc) rc = await_snapshot();
    if (!rc && !hooks->probe) rc = hooks->foreground(hooks->context, live_local_tick);
    live_local_shutdown();
    /* No more UI ticks. Retire the installed surface before
     * closing provider resources, including after a failed start. */
    xiaotai_live_ui_surface_uninstall();
    if (present) xiaotai_live_surface_close();
    present = false;
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    hooks->station_close();
    xiaotai_at_reset();
    return rc ? 75 : 0;
}
