// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_PWM_API_VERSION_MAJOR 1U
#define XIAOTAI_PWM_API_VERSION_MINOR 1U
#define XIAOTAI_PWM_API_VERSION_PATCH 0U

typedef struct xiaotai_pwm xiaotai_pwm_t;

/* open: active high, automatic route and resolution. set: 1..limit Hz,
 * logical active duty 0..1000000 ppm. Endpoints are constant low/high
 * respectively, or high/low when active_low is 1. Return quantized values
 * on success. On set failure actual_hz and actual_ppm are unchanged.
 * Restore the previous waveform (initially inactive) on a best-effort
 * basis. Close to force a safe physical level after a hardware error. */
typedef struct {
    xiaotai_err_t (*open)(uint32_t pin, xiaotai_pwm_t **out);
    xiaotai_err_t (*set)(xiaotai_pwm_t *, uint32_t hz, uint32_t duty_ppm,
                         uint32_t *actual_hz, uint32_t *actual_ppm);
    xiaotai_err_t (*close)(xiaotai_pwm_t *);
} xiaotai_pwm_ops_t;

#define XIAOTAI_PWM_CONFIG 1U

/* All zero is equivalent to open. active_low and explicit_route are 0/1.
 * Explicit routes use zero-based hardware indices (including 0/0), with
 * bounds checked by the platform. Automatic allocation requires both
 * indices zero and skips all reserved timers and channels, including
 * explicit claims. Each handle exclusively owns its pin, timer and channel.
 * resolution_bits: 0 for automatic, otherwise 1..31. set selects frequency.
 * Malformed arguments: XIAOTAI_ERR_INVALID_ARG. Missing hardware route:
 * XIAOTAI_ERR_NOT_FOUND. Unsupported routing or resolution:
 * XIAOTAI_ERR_NOT_SUPPORTED. Reservation conflict: XIAOTAI_ERR_BUSY. */
typedef struct {
    uint32_t active_low, explicit_route, timer, channel, resolution_bits;
} xiaotai_pwm_config_t;

/* Optional v1.1 suffix. Check minor, XIAOTAI_PWM_CONFIG, full ops_size and
 * both callbacks before use. Serialize calls on a handle in task context.
 * open_config copies the configuration and drives inactive before first set.
 * Invalid arguments, unsupported options or BUSY acquire no resources.
 * Both open and open_config handles accept base.close (inactive) or
 * close_at (physical level 0/1, independent of polarity). Hand off directly
 * to GPIO at the target level without glitches or an intermediate inactive
 * or inverted level. Success releases all claims and leaves GPIO driving
 * that level until reconfigured. On failure retain the handle and retry
 * only base.close or close_at. */
typedef struct {
    xiaotai_pwm_ops_t base;
    xiaotai_err_t (*open_config)(uint32_t pin, const xiaotai_pwm_config_t *config,
                                 xiaotai_pwm_t **out);
    xiaotai_err_t (*close_at)(xiaotai_pwm_t *, uint32_t level);
} xiaotai_pwm_config_ops_t;

#ifdef __cplusplus
}
#endif
