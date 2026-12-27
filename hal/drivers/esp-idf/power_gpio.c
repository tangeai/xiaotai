// SPDX-License-Identifier: MIT
#include "xiaotai/drivers/power_gpio.h"
#include "output_ops.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define RAMP_STEP_MS 2u

/* Board init is serialized. Keep plain outputs for the board lifetime:
 * closing a GPIO resets the pin. Keep failed PWM handoffs for close-only retry. */
typedef struct rail {
    int pin;
    xiaotai_gpio_t *output;
    xiaotai_pwm_t *pending;
    const xiaotai_pwm_config_ops_t *pwm;
    uint32_t off;
    struct rail *next;
} rail_t;

static rail_t *rails;

static xiaotai_err_t ramp(rail_t *r, const xiaotai_power_gpio_config_t *c)
{
    const xiaotai_pwm_config_ops_t *pwm = output_pwm(c->ramp_hz);
    if (!pwm) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (r->output) {
        const xiaotai_gpio_ops_t *gpio = output_gpio();
        if (!gpio) return XIAOTAI_ERR_NOT_SUPPORTED;
        const xiaotai_err_t err = gpio->close(r->output);
        if (err) return err;
        r->output = NULL;
    }
    const xiaotai_pwm_config_t route = {
        .active_low = c->active_low, .explicit_route = 1, .timer = c->ramp_timer,
        .channel = c->ramp_channel, .resolution_bits = 8,
    };
    xiaotai_pwm_t *wave = NULL;
    xiaotai_err_t err = pwm->open_config(c->pin, &route, &wave);
    if (err) return err; /* A busy pin belongs to another client. */

    const uint32_t steps = c->ramp_ms < RAMP_STEP_MS ? 1u : c->ramp_ms / RAMP_STEP_MS;
    for (uint32_t i = 1; i <= steps; ++i) {
        uint32_t hz, ppm;
        err = pwm->base.set(wave, c->ramp_hz, (uint32_t)(UINT64_C(1000000) * i / steps), &hz, &ppm);
        if (err) break;
        xiaotai_delay_ms(RAMP_STEP_MS);
    }
    const uint32_t off = c->active_low;
    const xiaotai_err_t close = pwm->close_at(wave, err ? off : !off);
    if (close && pwm->close_at(wave, off)) {
        r->pending = wave;
        r->pwm = pwm;
        r->off = off;
    }
    return err ? err : close;
}

static xiaotai_err_t drive(const xiaotai_power_gpio_config_t *c, bool on)
{
    if (!c || c->pin < 0 || (on && c->ramp_ms && (!c->ramp_hz || c->ramp_timer < 0 || c->ramp_channel < 0)))
        return XIAOTAI_ERR_INVALID_ARG;
    rail_t **slot = &rails;
    while (*slot && (*slot)->pin != c->pin) slot = &(*slot)->next;
    if (!*slot) {
        *slot = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(rail_t));
        if (!*slot) return XIAOTAI_ERR_NO_MEM;
        (*slot)->pin = c->pin;
    }
    rail_t *r = *slot;
    if (r->pending) {
        const xiaotai_err_t err = r->pwm->close_at(r->pending, r->off);
        if (err) return err;
        r->pending = NULL;
    }
    xiaotai_err_t err;
    if (on && c->ramp_ms) {
        err = ramp(r, c);
    } else {
        const xiaotai_gpio_ops_t *gpio = output_gpio();
        const uint32_t level = on != c->active_low;
        if (!gpio) err = XIAOTAI_ERR_NOT_SUPPORTED;
        else if (r->output) err = gpio->write(r->output, level, OUTPUT_TIMEOUT_MS);
        else err = gpio->open(c->pin, XIAOTAI_GPIO_OUTPUT, level, OUTPUT_TIMEOUT_MS, &r->output);
    }
    if (!r->pending && !r->output) {
        *slot = r->next;
        xiaotai_mem_free(r);
    }
    return err;
}

xiaotai_err_t xiaotai_power_gpio_on(const xiaotai_power_gpio_config_t *config)
{
    return drive(config, true);
}

xiaotai_err_t xiaotai_power_gpio_off(const xiaotai_power_gpio_config_t *config)
{
    return drive(config, false);
}
