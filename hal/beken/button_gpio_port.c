// SPDX-License-Identifier: MIT
/* Portable L5 GPIO button input adapter (xiaotai/drivers/button_gpio.h) over
 * the unified L7 GPIO port interface (XIAOTAI_CHIP_GPIO). Pure C11; zero
 * vendor SDK or RTOS headers. */
#include "xiaotai/drivers/button_gpio.h"

#include <stdio.h>
#include <string.h>

#include "beken_hooks.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/os.h"

#define BK_MAX_BUTTONS 8U

typedef struct {
    xiaotai_input_t part;
    xiaotai_button_gpio_config_t config;
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_gpio_t *pin;
    bool open;
    bool stable;
    bool candidate;
    bool armed;
    uint16_t held_ms;
    int64_t sampled_us;
    uint32_t presses;
    uint32_t releases;
} bk_button_t;

static bk_button_t s_buttons[BK_MAX_BUTTONS];
static size_t s_count;

static bool read_pressed(const bk_button_t *b)
{
    uint32_t level = b->config.active_low ? 1U : 0U;
    if (b->gpio && b->pin && b->gpio->read) {
        if (b->gpio->read(b->pin, &level, 5U) != XIAOTAI_OK) {
            return b->stable;
        }
    }
    return (level != 0U) != b->config.active_low;
}

static uint16_t held_since(bk_button_t *b)
{
    const int64_t now = xiaotai_time_us();
    const int64_t then = b->sampled_us;
    b->sampled_us = now;
    const int64_t ms = (then && now > then) ? (now - then + 500) / 1000 : 0;
    if (ms < (int64_t)(2U * XIAOTAI_INPUT_POLL_MS)) return XIAOTAI_INPUT_POLL_MS;
    if (ms >= 1000) return 1000U;
    return (uint16_t)ms;
}

static xiaotai_err_t open_button(void *self)
{
    bk_button_t *b = (bk_button_t *)self;
    const bool pressed = read_pressed(b);
    b->stable = pressed;
    b->candidate = pressed;
    b->armed = !pressed;
    b->held_ms = 0U;
    b->sampled_us = xiaotai_time_us();
    b->open = true;
    return XIAOTAI_OK;
}

static uint32_t poll_button(void *self)
{
    bk_button_t *b = (bk_button_t *)self;
    if (!b->open) return 0U;
    const uint16_t elapsed = held_since(b);
    const bool pressed = read_pressed(b);
    if (b->candidate != pressed) {
        b->candidate = pressed;
        b->held_ms = 0U;
    } else if (b->stable != pressed) {
        const uint32_t sum = (uint32_t)b->held_ms + elapsed;
        b->held_ms = sum > UINT16_MAX ? UINT16_MAX : (uint16_t)sum;
    }
    const uint16_t debounce = b->config.debounce_ms ? b->config.debounce_ms : XIAOTAI_BUTTON_GPIO_DEBOUNCE_MS;
    if (b->stable == pressed || b->held_ms < debounce) return 0U;
    b->stable = pressed;
    if (!b->armed) {
        if (!pressed) b->armed = true;
        return 0U;
    }
    if (pressed) ++b->presses;
    else ++b->releases;
    return pressed ? XIAOTAI_INPUT_PRESSED : XIAOTAI_INPUT_RELEASED;
}

xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *config,
                                         const xiaotai_input_t **input)
{
    if (input) *input = NULL;
    if (!config || !input || config->pin < 0 || !config->role || !*config->role) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (s_count >= BK_MAX_BUTTONS) return XIAOTAI_ERR_NO_MEM;

    const xiaotai_chip_cap_t *cap = xiaotai_beken_chip_query(XIAOTAI_CHIP_GPIO);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_GPIO ||
        cap->major != 1U || !cap->ops || cap->ops_size < sizeof(xiaotai_gpio_ops_t)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const xiaotai_gpio_ops_t *gpio = (const xiaotai_gpio_ops_t *)cap->ops;
    if (!gpio->open || !gpio->read || !gpio->close) return XIAOTAI_ERR_NOT_SUPPORTED;

    xiaotai_gpio_t *handle = NULL;
    const xiaotai_err_t rc = gpio->open((uint32_t)config->pin, XIAOTAI_GPIO_INPUT, 0U, 50U, &handle);
    if (rc != XIAOTAI_OK) return rc;

    const xiaotai_err_t pull_rc = xiaotai_beken_gpio_set_pull((uint32_t)config->pin, config->pullup);
    if (pull_rc != XIAOTAI_OK) {
        (void)gpio->close(handle);
        return pull_rc;
    }

    bk_button_t *b = &s_buttons[s_count++];
    memset(b, 0, sizeof(*b));
    b->config = *config;
    b->gpio = gpio;
    b->pin = handle;
    b->part = (xiaotai_input_t){
        .desc = {
            .kind = XIAOTAI_INPUT_BUTTON,
            .role = config->role,
            .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED,
        },
        .open = open_button,
        .poll = poll_button,
        .self = b,
    };
    *input = &b->part;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_button_gpio_pressed(const xiaotai_input_t *input, bool *pressed)
{
    if (!input || !pressed || !input->self) return XIAOTAI_ERR_INVALID_ARG;
    *pressed = read_pressed((const bk_button_t *)input->self);
    return XIAOTAI_OK;
}

void xiaotai_button_gpio_report(const xiaotai_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!input || !write || !input->self) return;
    const bk_button_t *b = (const bk_button_t *)input->self;
    uint32_t level = 0U;
    if (b->gpio && b->pin && b->gpio->read) {
        (void)b->gpio->read(b->pin, &level, 5U);
    }
    char line[128];
    snprintf(line, sizeof(line), "button %s on gpio %d (active %s): level %u, %s, %u presses %u releases",
             b->config.role, b->config.pin, b->config.active_low ? "low" : "high",
             (unsigned)level, b->open ? "open" : "closed",
             (unsigned)b->presses, (unsigned)b->releases);
    write(ctx, line);
}

#ifdef XIAOTAI_BEKEN_HAL_TEST
void xiaotai_beken_button_gpio_test_reset(void)
{
    for (size_t i = 0U; i < s_count; ++i) {
        if (s_buttons[i].gpio && s_buttons[i].pin && s_buttons[i].gpio->close) {
            (void)s_buttons[i].gpio->close(s_buttons[i].pin);
        }
    }
    memset(s_buttons, 0, sizeof(s_buttons));
    s_count = 0U;
}
#endif
