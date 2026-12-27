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

/* open: active high, automatic route and resolution. set: logical active
 * duty in ppm, 1..limit Hz. Return actual quantized values on success. */
typedef struct {
    xiaotai_err_t (*open)(uint32_t pin, xiaotai_pwm_t **out);
    xiaotai_err_t (*set)(xiaotai_pwm_t *, uint32_t hz, uint32_t duty_ppm,
                         uint32_t *actual_hz, uint32_t *actual_ppm);
    xiaotai_err_t (*close)(xiaotai_pwm_t *);
} xiaotai_pwm_ops_t;

#define XIAOTAI_PWM_CONFIG 1U

/* All zero is equivalent to open. active_low and explicit_route are 0/1.
 * Automatic allocation requires both indices zero. Explicit routes reserve
 * timer and channel independently (each 0..3, including the pair 0/0).
 * resolution_bits: 0 for automatic, otherwise 1..31. Unsupported hardware
 * combinations return NOT_SUPPORTED. Frequency is selected by set. */
typedef struct {
    uint32_t active_low, explicit_route, timer, channel, resolution_bits;
} xiaotai_pwm_config_t;

/* Optional v1.1 suffix. Check minor, XIAOTAI_PWM_CONFIG, full ops_size and
 * both callbacks before use. Serialize calls on a handle in task context.
 * open_config copies the configuration and drives inactive before first set.
 * Invalid arguments, unsupported options or BUSY acquire no resources.
 * base.close drives inactive. close_at selects a physical level (0/1)
 * independent of polarity. Success leaves GPIO driving that level until
 * reconfigured and releases all claims. On close failure retain the handle
 * and retry close only. On set failure outputs are unchanged; restoration
 * of the previous waveform is best effort. Close to force a safe level. */
typedef struct {
    xiaotai_pwm_ops_t base;
    xiaotai_err_t (*open_config)(uint32_t pin, const xiaotai_pwm_config_t *config,
                                 xiaotai_pwm_t **out);
    xiaotai_err_t (*close_at)(xiaotai_pwm_t *, uint32_t level);
} xiaotai_pwm_config_ops_t;

#ifdef __cplusplus
}
#endif
