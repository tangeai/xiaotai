// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_PWM_API_VERSION_MAJOR 1U
#define XIAOTAI_PWM_API_VERSION_MINOR 0U
#define XIAOTAI_PWM_API_VERSION_PATCH 0U

typedef struct xiaotai_pwm xiaotai_pwm_t;

/* Active high. Return actual quantized values on success. */
typedef struct {
    xiaotai_err_t (*open)(uint32_t pin, xiaotai_pwm_t **out);
    xiaotai_err_t (*set)(xiaotai_pwm_t *, uint32_t hz, uint32_t duty_ppm,
                         uint32_t *actual_hz, uint32_t *actual_ppm);
    xiaotai_err_t (*close)(xiaotai_pwm_t *);
} xiaotai_pwm_ops_t;

#ifdef __cplusplus
}
#endif
