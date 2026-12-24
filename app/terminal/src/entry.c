// SPDX-License-Identifier: MIT
#include "xiaotai/runtime.h"
#include "xiaotai/console.h"
#include "xiaotai/terminal_ui.h"

static bool visible;

static int start(xiaotai_runtime_t *ctx)
{
    /* The local interface remains usable without a functioning touch panel. */
    visible = !ctx->options->probe && !ctx->options->offline && !app_ui_start();
    return 0;
}
static unsigned poll_ui(void) { return visible ? app_ui_tick() : 25; }
static int stop(void)
{
    if (visible) app_ui_stop();
    visible = false;
    return 0;
}
const xiaotai_entry_module_t xt_interface_entry = {
    .start = start, .poll = poll_ui, .stop = stop, .command = xt_console_request
};
