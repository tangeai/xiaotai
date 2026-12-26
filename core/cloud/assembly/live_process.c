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

static int serve(const xt_process_t *hooks)
{
    int rc = hooks->listen(xt_console_request);
    if (rc) return rc;
    int64_t next = 0;
    while (!hooks->quit() && !xt_live_ui_exit_requested()) {
        int64_t now = xiaotai_time_us();
        if (now >= next) {
            xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
            if (!xiaotai_ui_snapshot(&s))
                hooks->station_tick(s.online, s.call.state || s.ai.state || s.view.state || s.room.state);
            if (interactive) live_local_tick();
            next = now + 200000;
        }
        unsigned delay = present ? xt_live_present() : 25;
        xiaotai_delay_ms(!delay ? 1 : delay < 25 ? delay : 25);
    }
    if (interactive) live_local_shutdown();
    hooks->disconnect();
    return 0;
}

int xt_live_process(const xt_process_t *hooks)
{
    if (!hooks || !hooks->station_close || (!hooks->probe && (!hooks->quit ||
        !hooks->listen || !hooks->disconnect || !hooks->station_tick))) return 78;
    live_local_layout(hooks->portrait);
    interactive = !hooks->probe && !hooks->offline;
    xiaotai_app_start(interactive ? hooks->url : NULL, NULL);
    int rc = xiaotai_live_start_last_error();
    if (!rc) {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
        rc = xiaotai_ui_snapshot(&s);
        if (!rc && !s.revision) rc = XIAOTAI_ERR_INVALID_STATE;
        if (!rc && present) rc = xt_live_ui_begin();
        if (!rc && !hooks->probe) rc = serve(hooks);
    }
    /* No more UI ticks. Retire LVGL and its borrowed callbacks before
     * closing provider resources, including after a failed start. */
    xiaotai_live_ui_surface_uninstall();
    xt_live_ui_release();
    if (present) xiaotai_live_surface_close();
    present = false;
    hooks->station_close();
    xiaotai_framework_reset();
    xiaotai_live_start_reset();
    xiaotai_at_reset();
    return rc ? 75 : 0;
}
