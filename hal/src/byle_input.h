// SPDX-License-Identifier: MIT
#pragma once
/* Private binding for the single SDK-managed input. The board assembly
 * supplies the port's PB1 number and a static logical role. The caller
 * schedules live_prepare after its guard. Creation takes no sample. */
#include <string.h>
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/hal.h"
#include "xiaotai_sdk_managed.h"

static inline xiaotai_err_t xt_byle_input_create(int pb1, const char *role,
                                                 const xiaotai_input_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (strcmp(XIAOTAI_SDK_BUTTONS_PIN, "PB1") != 0 ||
        !XIAOTAI_SDK_BUTTONS_ACTIVE_LOW || !XIAOTAI_SDK_BUTTONS_PULLUP) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const xiaotai_button_gpio_config_t config = {
        .pin = pb1, .role = role,
        .active_low = XIAOTAI_SDK_BUTTONS_ACTIVE_LOW,
        .pullup = XIAOTAI_SDK_BUTTONS_PULLUP,
        /* The shared adapter debounces three samples at 10 ms intervals. */
        .debounce_ms = 20U,
    };
    return xiaotai_button_gpio_create(&config, out);
}
