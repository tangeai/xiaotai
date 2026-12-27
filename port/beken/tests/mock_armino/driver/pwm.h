// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef uint32_t pwm_chan_t;
#define PWM_ID_MAX 12
typedef struct {
    uint32_t period_cycle;
    uint32_t duty_cycle;
    uint32_t duty2_cycle;
    uint32_t duty3_cycle;
} pwm_init_config_t;

bk_err_t bk_pwm_init(pwm_chan_t ch, const pwm_init_config_t *cfg);
bk_err_t bk_pwm_start(pwm_chan_t ch);
bk_err_t bk_pwm_stop(pwm_chan_t ch);
bk_err_t bk_pwm_deinit(pwm_chan_t ch);
