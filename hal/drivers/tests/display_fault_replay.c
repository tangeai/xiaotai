// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include "../ili9342c/ili9342c.h"
#include "../st7789/st7789.h"
#include "../st7796/st7796.h"
#include "xiaotai/port/os.h"

static int64_t now, overshoot;
int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { now += 1000LL * ms + overshoot; }

// A deterministic deadline isolates the wait loop from model-specific preflight checks.
typedef struct { uint32_t ms; } transaction_t;
static uint32_t left(transaction_t t)
{
    uint32_t elapsed = now / 1000;
    return elapsed < t.ms ? t.ms - elapsed : 0;
}
static bool expired(transaction_t t) { return t.ms && !left(t); }
#include "../display_common/delay.h"

static void replay_delay(void)
{
    assert(delay((transaction_t){0}, 0) == 0);
    assert(delay((transaction_t){0}, 1) == XIAOTAI_ERR_TIMEOUT);
    assert(delay((transaction_t){10}, 10) == XIAOTAI_ERR_TIMEOUT);
    assert(now == 0);
    assert(delay((transaction_t){11}, 10) == 0 && now == 10000);
    assert(delay((transaction_t){10}, 0) == XIAOTAI_ERR_TIMEOUT);
    overshoot = 1000;
    assert(delay((transaction_t){21}, 10) == XIAOTAI_ERR_TIMEOUT);
    assert(now == 21000);
    overshoot = 0;
}

static unsigned handles[5];
static xiaotai_spi_t *const bus = (void *)&handles[0];
static xiaotai_gpio_t *const dc = (void *)&handles[1], *const lamp = (void *)&handles[2],
                            *const cs = (void *)&handles[3], *const reset = (void *)&handles[4];
static bool data, lit, selected, released;
static unsigned transfers, fail_at, lights, cs_edges;

static int pin(xiaotai_gpio_t *p, uint32_t level, uint32_t ms)
{
    if (p == dc) data = level;
    else if (p == lamp) {
        ++lights;
        lit = level;
        if (lit) now += 1000;
    } else if (p == cs) {
        assert(selected == !!level);
        ++cs_edges;
        selected = !level;
    } else {
        assert(p == reset);
        released = level;
        if (!level) now += 1000LL * ms;
        else assert(ms == 10);
    }
    return 0;
}

static int transfer(xiaotai_spi_t *b, const xiaotai_spi_segment_t *s, uint32_t n, uint32_t ms)
{
    (void)ms;
    assert(b == bus && n == 1 && s->tx && s->bytes && !s->pulse_cs);
    assert(data == (transfers != 0));
    return ++transfers == fail_at ? XIAOTAI_FAIL : 0;
}
static const xiaotai_gpio_ops_t gpio = {.write = pin};
static const xiaotai_spi_ops_t spi = {.transfer = transfer};

static void replay_write(void)
{
    const uint8_t pixels[2] = {0};
    for (fail_at = 1; fail_at <= 2; ++fail_at) {
        st7789_t a = {.bus = bus, .gpio = &gpio, .spi = &spi, .chunk = 4, .awake = true,
                      .cfg = {.dc = dc, .width = 1, .height = 1}};
        st7796_t b = {.bus = bus, .gpio = &gpio, .spi = &spi, .chunk = 4, .state = ST7796_ACTIVE,
                      .cfg = {.dc = dc, .width = 1, .height = 1}};
        ili9342c_t c = {.bus = bus, .gpio = &gpio, .spi = &spi, .chunk = 4, .awake = true,
                        .cfg = {.dc = dc, .external_cs = cs, .width = 1, .height = 1}};
        transfers = 0;
        assert(st7789_write(&a, 0, 0, 1, 1, NULL, 2, 10) == XIAOTAI_ERR_INVALID_ARG);
        assert(st7789_write(&a, 0, 0, 1, 1, pixels, 0, 10) == XIAOTAI_ERR_INVALID_ARG);
        assert(st7796_write(&b, 0, 0, 1, 1, NULL, 2, 10) == XIAOTAI_ERR_INVALID_ARG);
        assert(st7796_write(&b, 0, 0, 1, 1, pixels, 0, 10) == XIAOTAI_ERR_INVALID_ARG);
        assert(!transfers);
        assert(st7789_write(&a, 0, 0, 1, 1, pixels, 2, 10) == XIAOTAI_FAIL);
        assert(transfers == fail_at && a.fault && !a.busy);
        transfers = 0;
        assert(st7796_write(&b, 0, 0, 1, 1, pixels, 2, 10) == XIAOTAI_FAIL);
        assert(transfers == fail_at && b.state == ST7796_FAULT && !b.busy);
        transfers = 0;
        cs_edges = 0;
        assert(ili9342c_write(&c, 0, 0, 1, 1, pixels, 2, 10) == XIAOTAI_FAIL);
        assert(transfers == fail_at && c.fault && cs_edges == 2 && !c.selected && !selected);
    }
}

static void replay_reset(void)
{
    st7789_t a = {.bus = bus, .gpio = &gpio, .fault = true, .cfg.reset = reset};
    st7796_t b = {.bus = bus, .gpio = &gpio, .state = ST7796_FAULT, .cfg.reset = reset};
    assert(st7789_close(&a, 500) == XIAOTAI_ERR_TIMEOUT);
    assert(released && a.fault && !a.busy && a.bus == bus);
    released = false;
    assert(st7796_close(&b, 500) == XIAOTAI_ERR_TIMEOUT);
    assert(released && b.state == ST7796_FAULT && !b.busy && b.bus == bus);
}

static void replay_frame(void)
{
    assert(st7789_frame_ready(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ili9342c_frame_ready(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    for (uint32_t ms = 0; ms <= 2; ++ms) {
        st7789_t a = {.bus = bus, .gpio = &gpio, .cfg.light = lamp};
        ili9342c_t b = {.bus = bus, .gpio = &gpio, .cfg.light = lamp};
        lights = 0;
        assert(st7789_frame_ready(&a, ms) == XIAOTAI_ERR_INVALID_STATE);
        assert(ili9342c_frame_ready(&b, ms) == XIAOTAI_ERR_INVALID_STATE);
        assert(!lights);
        a.awake = b.awake = true;
        int expected = ms == 1 ? XIAOTAI_ERR_TIMEOUT : 0;
        assert(st7789_frame_ready(&a, ms) == expected);
        assert(a.frame_ready == !expected && a.fault == !!expected && !a.busy && lit == !expected);
        assert(ili9342c_frame_ready(&b, ms) == expected);
        assert(b.frame_ready == !expected && b.fault == !!expected && !b.busy && lit == !expected);
        assert(lights == (expected ? 4u : 2u));
        unsigned before = lights;
        assert(st7789_frame_ready(&a, 0) == (expected ? XIAOTAI_ERR_INVALID_STATE : 0));
        assert(ili9342c_frame_ready(&b, 0) == (expected ? XIAOTAI_ERR_INVALID_STATE : 0));
        assert(lights == before);
    }
}

int main(void)
{
    replay_delay();
    replay_write();
    replay_reset();
    replay_frame();
    return 0;
}
