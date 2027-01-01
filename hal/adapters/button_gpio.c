// SPDX-License-Identifier: MIT
/* Portable L5 GPIO button input adapter (xiaotai/drivers/button_gpio.h) over
 * the unified L7 GPIO 1.1 port interface (XIAOTAI_CHIP_GPIO + XIAOTAI_GPIO_PULL).
 * Pure C11; zero vendor SDK or RTOS headers.
 *
 * Debounce follows the 2.x/3.0 button contract: a level counts once it has held
 * for debounce_ms, measured by elapsed time between polls (a late poll counts
 * the real elapsed interval up to 1000 ms). */
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/hal.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/port/chip.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/os.h"

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

enum {
    BUTTON_GPIO_MAX = 8U,
    BUTTON_GPIO_OPEN_TIMEOUT_MS = 50U,
    BUTTON_GPIO_READ_TIMEOUT_MS = 5U,
};

typedef struct {
    xiaotai_input_t part;
    xiaotai_button_gpio_config_t config;
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_gpio_t *pin;
    /* Serialize the pin and its sampled state with out-of-engine diagnostics. */
    xiaotai_mutex_t lock;
    bool open;
    bool sampled;
    bool stable;
    bool candidate;
    bool armed;
    uint16_t held_ms;
    int64_t sampled_us;
    uint32_t presses;
    uint32_t releases;
} button_t;

static button_t s_buttons[BUTTON_GPIO_MAX];
static size_t s_count;

#ifdef XIAOTAI_BUTTON_GPIO_TEST
static xiaotai_chip_query_t s_test_query;
static int64_t (*s_test_time_us)(void);

void xiaotai_button_gpio_test_set_query(xiaotai_chip_query_t fn);
void xiaotai_button_gpio_test_set_time(int64_t (*fn)(void));
void xiaotai_button_gpio_test_reset(void);

void xiaotai_button_gpio_test_set_query(xiaotai_chip_query_t fn) { s_test_query = fn; }
void xiaotai_button_gpio_test_set_time(int64_t (*fn)(void)) { s_test_time_us = fn; }

void xiaotai_button_gpio_test_reset(void)
{
    for (size_t i = 0U; i < s_count; ++i) {
        if (s_buttons[i].gpio && s_buttons[i].pin && s_buttons[i].gpio->close) {
            (void)s_buttons[i].gpio->close(s_buttons[i].pin);
        }
        xiaotai_mutex_deinit(&s_buttons[i].lock);
    }
    memset(s_buttons, 0, sizeof(s_buttons));
    s_count = 0U;
    s_test_query = NULL;
    s_test_time_us = NULL;
}
#endif

static const xiaotai_chip_cap_t *query_chip(uint32_t id)
{
#ifdef XIAOTAI_BUTTON_GPIO_TEST
    if (s_test_query) return s_test_query(id);
#endif
    return xiaotai_chip_query(id);
}

static int64_t now_us(void)
{
#ifdef XIAOTAI_BUTTON_GPIO_TEST
    if (s_test_time_us) return s_test_time_us();
#endif
    return xiaotai_time_us();
}

static xiaotai_err_t read_pressed(const button_t *b, bool *pressed)
{
    uint32_t level;
    const xiaotai_err_t err = b->gpio->read(b->pin, &level, BUTTON_GPIO_READ_TIMEOUT_MS);
    if (err == XIAOTAI_OK) *pressed = (level != 0U) != b->config.active_low;
    return err;
}

static uint16_t held_since(button_t *b)
{
    const int64_t now = now_us();
    const int64_t then = b->sampled_us;
    b->sampled_us = now;
    const int64_t ms = (then && now > then) ? (now - then + 500) / 1000 : 0;
    if (ms < (int64_t)(2U * XIAOTAI_INPUT_POLL_MS)) return XIAOTAI_INPUT_POLL_MS;
    if (ms >= 1000) return 1000U;
    return (uint16_t)ms;
}

/* A read failure cannot establish a released level. Retry once per poll
 * without making a transient bus error fatal to the whole board startup. */
static void try_first_sample(button_t *b)
{
    bool pressed;
    if (read_pressed(b, &pressed) != XIAOTAI_OK) return;
    b->stable = pressed;
    b->candidate = pressed;
    b->armed = !pressed;
    b->held_ms = 0U;
    b->sampled_us = now_us();
    b->sampled = true;
}

static xiaotai_err_t open_button(void *self)
{
    button_t *b = (button_t *)self;
    if (!xiaotai_mutex_lock(&b->lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_INVALID_STATE;
    b->open = true;
    b->sampled = false;
    b->armed = false;
    try_first_sample(b);
    xiaotai_mutex_unlock(&b->lock);
    return XIAOTAI_OK;
}

static uint32_t poll_locked(button_t *b)
{
    if (!b->open) return 0U;
    if (!b->sampled) {
        try_first_sample(b);
        return 0U;
    }
    const uint16_t elapsed = held_since(b);
    bool pressed;
    if (read_pressed(b, &pressed) != XIAOTAI_OK) {
        b->candidate = b->stable;
        b->held_ms = 0U;
        return 0U;
    }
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

static uint32_t poll_button(void *self)
{
    button_t *b = self;
    /* Bound contention to one read timeout. A missed poll leaves the
     * debounce clock at the last sample, just like a late engine tick. */
    if (!xiaotai_mutex_lock(&b->lock, BUTTON_GPIO_READ_TIMEOUT_MS)) return 0U;
    const uint32_t events = poll_locked(b);
    xiaotai_mutex_unlock(&b->lock);
    return events;
}

xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *config,
                                         const xiaotai_input_t **input)
{
    if (input) *input = NULL;
    if (!config || !input || config->pin < 0 || !config->role || !*config->role) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (s_count >= BUTTON_GPIO_MAX) return XIAOTAI_ERR_NO_MEM;

    const xiaotai_chip_cap_t *cap = query_chip(XIAOTAI_CHIP_GPIO);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_GPIO ||
        cap->major != 1U || cap->minor < 1U || (cap->features & XIAOTAI_GPIO_PULL) == 0U ||
        !cap->ops || cap->ops_size < sizeof(xiaotai_gpio_ops_t)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const xiaotai_gpio_ops_t *gpio = (const xiaotai_gpio_ops_t *)cap->ops;
    if (!gpio->open || !gpio->read || !gpio->close) return XIAOTAI_ERR_NOT_SUPPORTED;

    button_t *b = &s_buttons[s_count];
    memset(b, 0, sizeof(*b));
    const xiaotai_err_t err = xiaotai_mutex_init(&b->lock);
    if (err != XIAOTAI_OK) return err;

    const uint32_t direction = config->pullup ? XIAOTAI_GPIO_INPUT_PULL_UP : XIAOTAI_GPIO_INPUT_NO_PULL;
    xiaotai_gpio_t *handle = NULL;
    const xiaotai_err_t rc = gpio->open((uint32_t)config->pin, direction, 0U, BUTTON_GPIO_OPEN_TIMEOUT_MS, &handle);
    if (rc != XIAOTAI_OK || !handle) {
        if (handle) (void)gpio->close(handle);
        xiaotai_mutex_deinit(&b->lock);
        return rc != XIAOTAI_OK ? rc : XIAOTAI_FAIL;
    }

    ++s_count;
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
    button_t *b = input->self;
    if (!xiaotai_mutex_lock(&b->lock, 0U)) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t err = read_pressed(b, pressed);
    if (err != XIAOTAI_OK && b->sampled) {
        *pressed = b->stable;
        err = XIAOTAI_OK;
    }
    xiaotai_mutex_unlock(&b->lock);
    return err;
}

void xiaotai_button_gpio_report(const xiaotai_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!input || !write || !input->self) return;
    button_t *b = input->self;
    if (!xiaotai_mutex_lock(&b->lock, XIAOTAI_WAIT_FOREVER)) return;
    uint32_t level;
    const xiaotai_err_t err = b->gpio->read(b->pin, &level, BUTTON_GPIO_READ_TIMEOUT_MS);
    const bool open = b->open;
    const unsigned presses = b->presses;
    const unsigned releases = b->releases;
    xiaotai_mutex_unlock(&b->lock);

    /* Configuration is immutable. The output callback may re-enter the driver. */
    const char *raw = err == XIAOTAI_OK ? (level ? "1" : "0") : "unknown";
    char line[128];
    snprintf(line, sizeof(line), "button %s on gpio %d (active %s): level %s, %s, %u presses %u releases",
             b->config.role, b->config.pin, b->config.active_low ? "low" : "high",
             raw, open ? "open" : "closed", presses, releases);
    write(ctx, line);
}
