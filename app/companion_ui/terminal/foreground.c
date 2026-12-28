// SPDX-License-Identifier: MIT
/* Only the main task enters the panel. Drive the session owner via a
 * coalescing tick, never from console or display callbacks. */
#include "foreground.h"
#include "companion_console.h"
#include "xiaotai/ui_contract.h"
#include "../src/render_context.h"
#include <errno.h>

int xt_live_foreground(const void *context, void (*tick)(void))
{
    const xt_foreground_t *hooks = context;
    if (!hooks || !hooks->listen || !hooks->disconnect || !hooks->quit || !hooks->station_tick || !tick)
        return -EINVAL;
    if (hooks->interactive && xt_live_ui_begin()) return -EIO;
    int rc = hooks->listen(xt_console_request);
    if (rc) return rc;
    uint64_t next = 0;
    while (!hooks->quit() && !xt_live_ui_exit_requested()) {
        uint64_t now = ui_platform_millis();
        if (now >= next) {
            xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof(s)};
            if (!xiaotai_ui_snapshot(&s))
                hooks->station_tick(s.online, s.call.state || s.ai.state || s.view.state || s.room.state);
            if (hooks->interactive) tick();
            next = now + 200;
        }
        unsigned delay = hooks->interactive ? xt_live_present() : 25;
        ui_platform_pause(delay ? delay : 1);
    }
    hooks->disconnect();
    return 0;
}
