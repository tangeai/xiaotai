// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stddef.h>
#include <stdlib.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/drivers/power_gpio.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "output_query.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/pwm.h"
#include "xiaotai/port/os.h"

static unsigned steps, delays, opens, closes, fail_close, gpio_opens;
static bool low, fail_open, fail_set, claimed;
static uint32_t level;
static int token, codec_token, bus_port;
static uint32_t expected_channel = 2;
static unsigned codec_writes;

xiaotai_err_t xiaotai_board_hook_init(xiaotai_i2c_bus_t *bus);

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *bus)
{
    assert(bus == (const xiaotai_i2c_bus_t *)&bus_port);
    return bus_port;
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    assert(kind == XIAOTAI_MEM_INTERNAL);
    return calloc(count, size);
}

void xiaotai_mem_free(void *p)
{
    free(p);
}

static int start(uint32_t pin, const xiaotai_pwm_config_t *cfg, xiaotai_pwm_t **out)
{
    assert(!claimed && pin == 60 && cfg->active_low == low && cfg->resolution_bits == 8);
    assert(cfg->explicit_route && cfg->timer == 1 && cfg->channel == expected_channel);
    ++opens;
    if (fail_open) return XIAOTAI_ERR_BUSY;
    claimed = true;
    steps = delays = 0;
    level = low;
    *out = (xiaotai_pwm_t *)&token;
    return 0;
}

static int update(xiaotai_pwm_t *p, uint32_t hz, uint32_t ppm, uint32_t *actual, uint32_t *duty)
{
    assert(claimed && p == (xiaotai_pwm_t *)&token && hz == 100000 && steps == delays);
    ++steps;
    assert(ppm == 40000u * steps);
    if (fail_set && steps == 3) return XIAOTAI_ERR_TIMEOUT;
    *actual = hz;
    *duty = ppm;
    return 0;
}

void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms == 2 && claimed && steps == delays + 1);
    ++delays;
}

static int finish(xiaotai_pwm_t *p, uint32_t target)
{
    assert(claimed && p == (xiaotai_pwm_t *)&token);
    ++closes;
    if (fail_close) {
        --fail_close;
        return XIAOTAI_FAIL;
    }
    level = target;
    claimed = false;
    return 0;
}

static int pin_open(uint32_t pin, uint32_t direction, uint32_t initial, uint32_t ms, xiaotai_gpio_t **out)
{
    assert(!claimed && (pin == 56 || pin == 60) && direction == XIAOTAI_GPIO_OUTPUT && ms);
    if (pin == 56) ++codec_writes;
    ++gpio_opens;
    *out = (xiaotai_gpio_t *)(pin == 56 ? &codec_token : &token);
    level = initial;
    return 0;
}

static int pin_write(xiaotai_gpio_t *p, uint32_t value, uint32_t ms)
{
    assert(!claimed && p == (xiaotai_gpio_t *)&codec_token && ms);
    ++codec_writes;
    level = value;
    return 0;
}

static int pin_close(xiaotai_gpio_t *p)
{
    assert(p == (xiaotai_gpio_t *)&token);
    return 0;
}

static const xiaotai_pwm_config_ops_t pwm = {.open_config = start, .base.set = update, .close_at = finish};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_PWM, .major = 1, .minor = 1,
    .features = XIAOTAI_PWM_CONFIG, .limit = 100000, .ops_size = sizeof(pwm), .ops = &pwm,
};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_gpio_ops_t pins = {.open = pin_open, .write = pin_write, .close = pin_close};
    static const xiaotai_chip_cap_t gpio = {
        .struct_size = sizeof(gpio), .id = XIAOTAI_CHIP_GPIO, .major = 1,
        .ops_size = sizeof(pins), .ops = &pins,
    };
    return id == XIAOTAI_CHIP_PWM ? &cap : id == XIAOTAI_CHIP_GPIO ? &gpio : NULL;
}

const xiaotai_chip_query_t xiaotai_output_query = query;

int main(void)
{
    xiaotai_power_gpio_config_t rail = {.pin = 60, .ramp_ms = 50, .ramp_timer = 1, .ramp_channel = 2};
    int rc = xiaotai_power_gpio_on(&rail);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    rail.ramp_hz = 100000;
    cap.minor = 0;
    rc = xiaotai_power_gpio_on(&rail);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 1;
    cap.ops_size = sizeof(pwm.base);
    rc = xiaotai_power_gpio_on(&rail);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.ops_size = sizeof(pwm);
    cap.features = 0;
    rc = xiaotai_power_gpio_on(&rail);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED && !opens);
    cap.features = XIAOTAI_PWM_CONFIG;
    fail_open = true;
    rc = xiaotai_power_gpio_on(&rail);
    assert(rc == XIAOTAI_ERR_BUSY && !closes && !gpio_opens);
    fail_open = false;
    for (unsigned i = 0; i < 100; ++i) {
        low = rail.active_low = i % 2;
        unsigned before = closes;
        rc = xiaotai_power_gpio_on(&rail);
        assert(!rc && steps == 25 && delays == 25);
        assert(closes == before + 1 && level == !low && !claimed && !gpio_opens);
        fail_set = true;
        rc = xiaotai_power_gpio_on(&rail);
        assert(rc == XIAOTAI_ERR_TIMEOUT);
        assert(level == low && steps == 3 && delays == 2 && !claimed);
        fail_set = false;
    }
    fail_close = 1;
    rc = xiaotai_power_gpio_on(&rail);
    assert(rc == XIAOTAI_FAIL && !claimed && level == low);
    fail_close = 2;
    rc = xiaotai_power_gpio_on(&rail);
    assert(rc == XIAOTAI_FAIL && claimed);
    rc = xiaotai_power_gpio_off(&rail);
    assert(!rc && !claimed && level == low);
    rc = xiaotai_power_gpio_on(&rail);
    assert(!rc && level == !low);
    rc = xiaotai_power_gpio_off(&rail);
    assert(!rc && level == low);
    const xiaotai_power_gpio_config_t codec = {.pin = 56};
    unsigned before = gpio_opens;
    rc = xiaotai_power_gpio_on(&codec);
    assert(!rc && level == 1);
    rc = xiaotai_power_gpio_off(&codec);
    assert(!rc && !level && gpio_opens == before + 1);

    /* Exercise the actual board route and revision-specific codec supply. */
    expected_channel = 1;
    before = codec_writes;
    bus_port = 0;
    fail_open = true;
    assert(xiaotai_board_hook_init((xiaotai_i2c_bus_t *)&bus_port) == XIAOTAI_ERR_BUSY);
    assert(codec_writes == before + 2 && !level);
    bus_port = 1;
    assert(xiaotai_board_hook_init((xiaotai_i2c_bus_t *)&bus_port) == XIAOTAI_ERR_BUSY);
    assert(codec_writes == before + 2);
    fail_open = false;
    before = codec_writes;
    for (bus_port = 0; bus_port <= 1; ++bus_port) {
        unsigned count = opens;
        rc = xiaotai_board_hook_init((xiaotai_i2c_bus_t *)&bus_port);
        assert(!rc);
        assert(opens == count + 1 && delays == 25 && !level && !claimed);
        assert(codec_writes == before + 1);
    }
    return 0;
}
