// SPDX-License-Identifier: MIT
#if defined(XIAOTAI_HAL_INTEGRATED_AV) && XIAOTAI_HAL_INTEGRATED_AV
#include "xiaotai/companion_assembly.h"
#include "xiaotai/hal.h"
#include "xiaotai/integrated_av.h"
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
#include "xiaotai/panel.h"
#include "xiaotai/port/os.h"
#endif

int xt_device_prepare(uint32_t *needs)
{
    if (!needs || xiaotai_hal_init()) return 78;
    *needs = xiaotai_hal_needs();
    return 0;
}

int xt_device_recover(void)
{
    return xt_hal_av_recover() ? 75 : 0;
}

void xt_device_brightness(uint8_t percent)
{
#if defined(XIAOTAI_HAL_PANEL) && XIAOTAI_HAL_PANEL
    if (percent >= 5 && percent <= 100)
        xt_hal_panel_sync(percent, xiaotai_time_us() / 1000u);
#else
    (void)percent;
#endif
}
#endif
