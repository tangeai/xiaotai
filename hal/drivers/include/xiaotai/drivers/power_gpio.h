// SPDX-License-Identifier: MIT
#pragma once
/* A chip pin that switches a supply rail or a chip's power on, for the board's
 * init(): a plain output, or, with ramp_ms, a soft start that ramps a PWM on
 * the pin from off to fully on over ramp_ms (2 ms steps) so the rail's inrush
 * stays small, then holds the pin at the on level as a plain output (the pin
 * never sees an off gap). The PWM timer and channel are used only during the
 * ramp. Plain C, no platform types. */
#include <stdbool.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int pin;
    bool active_low;        /* on reads 0 */
    uint16_t ramp_ms;       /* 0: switch at once */
    uint32_t ramp_hz;       /* PWM frequency of the ramp; needed with ramp_ms */
    int ramp_timer, ramp_channel;
} xiaotai_power_gpio_config_t;

/* [board] Drives the pin to its on level (after the ramp, if any). A failed
 * ramp leaves the pin at its off level. */
xiaotai_err_t xiaotai_power_gpio_on(const xiaotai_power_gpio_config_t *config);

/* [board] Drives the pin to its off level at once. */
xiaotai_err_t xiaotai_power_gpio_off(const xiaotai_power_gpio_config_t *config);

#ifdef __cplusplus
}
#endif
