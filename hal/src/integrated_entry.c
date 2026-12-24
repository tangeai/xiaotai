// SPDX-License-Identifier: MIT
#if defined(XIAOTAI_HAL_INTEGRATED_AV) && XIAOTAI_HAL_INTEGRATED_AV
#include "xiaotai/runtime.h"
#include "xiaotai/hal.h"
#include "xiaotai/integrated_av.h"

static int recover(void)
{
    return xt_hal_av_recover() ? 75 : 0;
}

static int start(xiaotai_runtime_t *ctx)
{
    if (xiaotai_hal_init()) return 78;
    ctx->available_needs = xiaotai_hal_needs();
    if (!ctx->options->offline && !ctx->options->probe) return recover();
    return 0;
}
const xiaotai_entry_module_t xt_hardware_entry = {.start = start, .recover = recover};
#endif
