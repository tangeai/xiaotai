// SPDX-License-Identifier: MIT
#if defined(XIAOTAI_HAL_INTEGRATED_AV) && XIAOTAI_HAL_INTEGRATED_AV
#include "xiaotai/live_assembly.h"
#include "xiaotai/hal.h"
#include "xiaotai/integrated_av.h"
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/panel.h"
#endif

xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *needs, xiaotai_live_display_t *input)
{
    if (!needs || !input) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = xiaotai_hal_init();
    if (err) return err;
    *needs = xiaotai_hal_needs();
    *input = (xiaotai_live_display_t){.declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT};
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
    if (xt_hal_touch(0)) input->poll = xt_hal_poll_touch;
#endif
    return XIAOTAI_OK;
}

int xiaotai_live_device_recover(void)
{
    return xt_hal_av_recover() ? 75 : 0;
}
#endif
