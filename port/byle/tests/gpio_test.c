// SPDX-License-Identifier: MIT
#include "mock_gpio.h"
#include "byle_gpio.h"
#include "chip_suite.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/os.h"

#include <assert.h>
#include <stddef.h>
#include <stdio.h>

enum { PB1 = 1U << 1 };
struct mock_port_b mock_b;
static const xiaotai_gpio_ops_t *ops;
static bool locked, isr, contend;
static unsigned calls, failures, cost;
static int sample;
static int64_t now;

void spin_lock(unsigned *lock) { assert(!locked && !*lock); locked = true; *lock = 1; }
void spin_unlock(unsigned *lock) { assert(locked && *lock); locked = false; *lock = 0; }
bool xiaotai_in_isr(void) { return isr; }
int64_t xiaotai_time_us(void) { assert(!locked); return now; }

static int open_pin(uint32_t timeout, xiaotai_gpio_t **out)
{
    return ops->open(BYLE_GPIO_PB1, XIAOTAI_GPIO_INPUT_PULL_UP, 0, timeout, out);
}

static int set(uint32_t pin, uint32_t *reg, int enabled)
{
    assert(!locked && pin == IO_PORTB_01 && (enabled == 0 || enabled == 1));
    if (contend) {
        contend = false;
        xiaotai_gpio_t *other = NULL;
        assert(open_pin(0, &other) == XIAOTAI_ERR_BUSY && !other);
    }
    now += cost;
    ++calls;
    const bool fail = failures & 1U;
    failures >>= 1;
    if (fail) return -22;
    if (enabled) *reg |= PB1;
    else *reg &= ~PB1;
    return 0;
}

int gpio_set_direction(uint32_t pin, uint32_t dir)
{
    assert(dir == 1);
    return set(pin, &mock_b.DIR, 1);
}
int gpio_set_die(uint32_t pin, int enable) { return set(pin, &mock_b.DIE, enable); }
int gpio_set_pull_up(uint32_t pin, int enable) { return set(pin, &mock_b.PU, enable); }
int gpio_set_pull_down(uint32_t pin, int enable) { return set(pin, &mock_b.PD, enable); }
int gpio_read(uint32_t pin)
{
    assert(!locked && pin == IO_PORTB_01);
    now += cost;
    ++calls;
    return sample;
}

static void restored(void)
{
    assert(mock_b.DIR == 3 && mock_b.DIE == 1 && mock_b.PU == 1 && mock_b.PD == 3);
}

int main(void)
{
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_PCM));
    assert(!xiaotai_chip_query(XIAOTAI_CHIP_BLE_PROVISION));
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_GPIO);
    assert(chip_check_cap(xiaotai_chip_query(0), 0, XIAOTAI_CHIP_API_VERSION_MINOR) == XIAOTAI_OK);
    assert(chip_check_cap(cap, XIAOTAI_CHIP_GPIO, 1) == XIAOTAI_OK);
    assert(cap->features == XIAOTAI_GPIO_PULL && !cap->limit && !xiaotai_chip_query(UINT32_MAX));
    ops = cap->ops;
    assert(!ops->subscribe && !ops->unsubscribe && !ops->bind && !ops->unbind);

    xiaotai_gpio_t *pin = NULL;
    assert(open_pin(0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->open(17, 99, 0, 0, &pin) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->open(17, XIAOTAI_GPIO_INPUT_PULL_UP, 1, 0, &pin) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->open(17, XIAOTAI_GPIO_OUTPUT, 0, 0, &pin) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ops->open(17, XIAOTAI_GPIO_INPUT_NO_PULL, 0, 0, &pin) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ops->open(17, XIAOTAI_GPIO_INPUT_PULL_DOWN, 0, 0, &pin) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ops->open(16, XIAOTAI_GPIO_INPUT_PULL_UP, 0, 0, &pin) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(ops->open(UINT32_MAX, XIAOTAI_GPIO_INPUT_PULL_UP, 0, 0, &pin) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(open_pin(0, &pin) == XIAOTAI_ERR_BUSY); /* never take over an output */
    mock_b = (struct mock_port_b){.DIR = 3, .DIE = 1, .PU = 1, .PD = 3};
    isr = true;
    assert(open_pin(0, &pin) == XIAOTAI_ERR_INVALID_STATE);
    isr = false;
    assert(!pin && !calls);
    for (unsigned i = 0; i < 4; ++i) {
        failures = 1U << i;
        assert(open_pin(0, &pin) == XIAOTAI_FAIL && !pin);
        restored();
    }
    /* Failed pull-up and failed rollback: retry cleanup before taking a new snapshot. */
    failures = (1U << 3) | (1U << 4) | (1U << 5);
    assert(open_pin(0, &pin) == XIAOTAI_FAIL && !pin);
    assert(open_pin(0, &pin) == XIAOTAI_FAIL && !pin);
    assert(open_pin(0, &pin) == XIAOTAI_OK);
    assert(ops->close(pin) == XIAOTAI_OK);
    restored();
    pin = NULL;
    cost = 250;
    assert(open_pin(1, &pin) == XIAOTAI_ERR_TIMEOUT && !pin);
    restored();
    contend = true;
    assert(open_pin(0, &pin) == XIAOTAI_OK && pin && !contend);
    assert(mock_b.DIR == 3 && mock_b.DIE == 3 && mock_b.PU == 3 && mock_b.PD == 1);
    xiaotai_gpio_t *saved = pin;
    assert(open_pin(UINT32_MAX, &pin) == XIAOTAI_ERR_BUSY && pin == saved);
    uint32_t level = 42;
    assert(ops->read(NULL, &level, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->read(pin, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->write(pin, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->write(pin, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->write(NULL, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->close(NULL) == XIAOTAI_ERR_INVALID_ARG);
    isr = true;
    assert(ops->read(pin, &level, 0) == XIAOTAI_ERR_INVALID_STATE && level == 42);
    assert(ops->close(pin) == XIAOTAI_ERR_INVALID_STATE);
    isr = false;
    sample = -22;
    assert(ops->read(pin, &level, 0) == XIAOTAI_FAIL && level == 42);
    sample = 2;
    assert(ops->read(pin, &level, 0) == XIAOTAI_ERR_INVALID_RESPONSE && level == 42);
    sample = 0;
    cost = 999;
    assert(ops->read(pin, &level, 1) == XIAOTAI_OK && level == 0);
    level = 42;
    cost = 1000;
    assert(ops->read(pin, &level, 1) == XIAOTAI_ERR_TIMEOUT && level == 42);
    assert(ops->read(pin, &level, 0) == XIAOTAI_OK && level == 0);
    sample = 1;
    assert(ops->read(pin, &level, UINT32_MAX) == XIAOTAI_OK && level == 1);
    failures = 1;
    assert(ops->close(pin) == XIAOTAI_FAIL);
    assert(ops->read(pin, &level, 0) == XIAOTAI_ERR_INVALID_STATE && level == 1);
    assert(open_pin(0, &pin) == XIAOTAI_ERR_BUSY && pin == saved);
    assert(ops->close(pin) == XIAOTAI_OK);
    restored();
    assert(ops->open(17, XIAOTAI_GPIO_INPUT, 0, UINT32_MAX, &pin) == XIAOTAI_OK);
    assert(ops->close(pin) == XIAOTAI_OK);
    restored();
    puts("BR28 PB1 input passed");
    return 0;
}
