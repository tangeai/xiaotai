// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include "output_query.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"

#define OUTPUT_TIMEOUT_MS 50u

static inline const xiaotai_gpio_ops_t *output_gpio(void)
{
    if (!xiaotai_output_query) return NULL;
    const xiaotai_chip_cap_t *c = xiaotai_output_query(XIAOTAI_CHIP_GPIO);
    if (!c || c->struct_size < sizeof(*c) || c->id != XIAOTAI_CHIP_GPIO ||
        c->major != XIAOTAI_GPIO_API_VERSION_MAJOR || c->ops_size < sizeof(xiaotai_gpio_ops_t))
        return NULL;
    const xiaotai_gpio_ops_t *ops = c->ops;
    return ops && ops->open && ops->write && ops->close ? ops : NULL;
}

static inline const xiaotai_pwm_config_ops_t *output_pwm(uint32_t hz)
{
    if (!xiaotai_output_query) return NULL;
    const xiaotai_chip_cap_t *c = xiaotai_output_query(XIAOTAI_CHIP_PWM);
    if (!c || c->struct_size < sizeof(*c) || c->id != XIAOTAI_CHIP_PWM ||
        c->major != XIAOTAI_PWM_API_VERSION_MAJOR || c->minor < 1 || !(c->features & XIAOTAI_PWM_CONFIG) ||
        c->ops_size < sizeof(xiaotai_pwm_config_ops_t) || hz > c->limit)
        return NULL;
    const xiaotai_pwm_config_ops_t *ops = c->ops;
    return ops && ops->open_config && ops->base.set && ops->close_at ? ops : NULL;
}
