// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/button_gpio.h. The debounce follows the 2.x button
 * part: a level counts once it held debounce_ms, measured by the time between
 * polls (a late poll counts the time it really waited, up to one second). */
#include "xiaotai/drivers/button_gpio.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "xiaotai/port/os.h"

#define MAX_BUTTONS 4

typedef struct {
    xiaotai_input_t part;
    xiaotai_button_gpio_config_t config;
    bool open, stable, candidate, armed;
    uint16_t held_ms;
    int64_t sampled_us;
    uint32_t presses, releases;
} button_t;

static button_t s_buttons[MAX_BUTTONS];
static size_t s_count;

static bool read_pressed(const button_t *b) { return (gpio_get_level(b->config.pin) != 0) != b->config.active_low; }

static uint16_t held_since(button_t *b)
{
    const int64_t now = xiaotai_time_us(), then = b->sampled_us;
    b->sampled_us = now;
    const int64_t ms = then && now > then ? (now - then + 500) / 1000 : 0;
    return ms < 2 * XIAOTAI_INPUT_POLL_MS ? XIAOTAI_INPUT_POLL_MS : ms >= 1000 ? 1000U : (uint16_t)ms;
}

static xiaotai_err_t open_button(void *self)
{
    button_t *b = self;
    const bool pressed = read_pressed(b);
    b->stable = pressed;
    b->candidate = pressed;
    b->armed = !pressed;
    b->held_ms = 0;
    b->sampled_us = xiaotai_time_us();
    b->open = true;
    return XIAOTAI_OK;
}

static uint32_t poll_button(void *self)
{
    button_t *b = self;
    if (!b->open) return 0;
    const uint16_t elapsed = held_since(b);
    const bool pressed = read_pressed(b);
    if (b->candidate != pressed) {
        b->candidate = pressed;
        b->held_ms = 0;
    } else if (b->stable != pressed) {
        const uint32_t sum = (uint32_t)b->held_ms + elapsed;
        b->held_ms = sum > UINT16_MAX ? UINT16_MAX : (uint16_t)sum;
    }
    const uint16_t debounce = b->config.debounce_ms ? b->config.debounce_ms : XIAOTAI_BUTTON_GPIO_DEBOUNCE_MS;
    if (b->stable == pressed || b->held_ms < debounce) return 0;
    b->stable = pressed;
    if (!b->armed) {
        if (!pressed) b->armed = true;
        return 0;
    }
    if (pressed) ++b->presses;
    else ++b->releases;
    return pressed ? XIAOTAI_INPUT_PRESSED : XIAOTAI_INPUT_RELEASED;
}

xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *config, const xiaotai_input_t **input)
{
    if (input) *input = NULL;
    if (!config || !input || config->pin < 0 || !config->role || !*config->role) return XIAOTAI_ERR_INVALID_ARG;
    if (s_count >= MAX_BUTTONS) return XIAOTAI_ERR_NO_MEM;
    const gpio_config_t pin = {
        .pin_bit_mask = 1ull << config->pin, .mode = GPIO_MODE_INPUT,
        .pull_up_en = config->pullup ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
    };
    if (gpio_config(&pin) != ESP_OK) return XIAOTAI_FAIL;
    button_t *b = &s_buttons[s_count++];
    memset(b, 0, sizeof(*b));
    b->config = *config;
    b->part = (xiaotai_input_t){
        .desc = {.kind = XIAOTAI_INPUT_BUTTON, .role = config->role,
                 .events = XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED},
        .open = open_button, .poll = poll_button, .self = b};
    *input = &b->part;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_button_gpio_pressed(const xiaotai_input_t *input, bool *pressed)
{
    if (!input || !pressed) return XIAOTAI_ERR_INVALID_ARG;
    *pressed = read_pressed(input->self);
    return XIAOTAI_OK;
}

void xiaotai_button_gpio_report(const xiaotai_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!input || !write) return;
    const button_t *b = input->self;
    char line[128];
    snprintf(line, sizeof(line), "button %s on gpio %d (active %s): level %d, %s, %u presses %u releases",
             b->config.role, b->config.pin, b->config.active_low ? "low" : "high", gpio_get_level(b->config.pin),
             b->open ? "open" : "closed", (unsigned)b->presses, (unsigned)b->releases);
    write(ctx, line);
}
