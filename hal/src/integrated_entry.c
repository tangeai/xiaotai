// SPDX-License-Identifier: MIT
#if defined(XIAOTAI_HAL_INTEGRATED_AV) && XIAOTAI_HAL_INTEGRATED_AV
#include "xiaotai/runtime.h"
#include "xiaotai/hal.h"
#include "xiaotai/integrated_av.h"
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/panel.h"
#include "xiaotai/port/os.h"
static const xiaotai_runtime_t *runtime;

static unsigned poll_panel(void)
{
    if (runtime && runtime->backlight.valid)
        xt_hal_panel_sync(runtime->backlight.percent, xiaotai_time_us() / 1000u);
    return 25;
}

static int stop(void)
{
    runtime = NULL;
    return 0;
}
#endif

static int recover(void)
{
    return xt_hal_av_recover() ? 75 : 0;
}

static int start(xiaotai_runtime_t *ctx)
{
    if (xiaotai_hal_init()) return 78;
    ctx->available_needs = xiaotai_hal_needs();
    if (!ctx->options->offline && !ctx->options->probe && recover()) return 75;
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
    runtime = ctx;
#endif
    return 0;
}
const xiaotai_entry_module_t xt_hardware_entry = {
    .start = start, .recover = recover,
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
    .poll = poll_panel, .stop = stop,
#endif
};
#endif
