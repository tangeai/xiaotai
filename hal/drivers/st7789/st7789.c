// SPDX-License-Identifier: MIT
#include "st7789.h"
#include "xiaotai/port/os.h"

enum { CLEANUP_TIMEOUT_MS = 10U };

typedef struct {
    st7789_t *d;
    uint32_t ms;
    int64_t start;
} transaction_t;

static uint32_t left(transaction_t t)
{
    if (!t.ms || t.ms == UINT32_MAX) return t.ms;
    int64_t delta = xiaotai_time_us() - t.start;
    if (delta <= 0) return t.ms;
    uint64_t elapsed = (uint64_t)delta / 1000u;
    return elapsed >= t.ms ? 0 : t.ms - (uint32_t)elapsed;
}
static bool expired(transaction_t t) { return t.ms && !left(t); }
static int delay(transaction_t t, uint32_t ms)
{
    int64_t end = xiaotai_time_us() + 1000LL * ms;
    for (;;) {
        int64_t us = end - xiaotai_time_us();
        if (us <= 0) return expired(t) ? XIAOTAI_ERR_TIMEOUT : 0;
        uint32_t remaining = (us + 999) / 1000;
        if (left(t) <= remaining) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(remaining);
    }
}
static int pin(transaction_t t, xiaotai_gpio_t *p, bool high)
{
    uint32_t ms = left(t);
    if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
    return t.d->gpio->write(p, high, ms);
}
static int light(transaction_t t, bool on)
{
    const st7789_config_t *c = &t.d->cfg;
    if (expired(t)) return XIAOTAI_ERR_TIMEOUT;
    if (c->light) return pin(t, c->light, on != c->active_low);
    if (!c->pwm) return 0;
    uint32_t duty = on ? c->brightness_ppm : 0, hz = 0, actual = 0;
    if (c->active_low) duty = 1000000 - duty;
    int e = t.d->pwm->set(c->pwm, c->hz, duty, &hz, &actual);
    if (e) return e;
    if (!hz || actual > 1000000 || (!on && actual != duty)) return XIAOTAI_ERR_INVALID_RESPONSE;
    return 0;
}

// ST7789VW/V2 §§8.4-8.6: native CS may pause after whole bytes.
// External selection is never pulsed. Every pixel chunk ends on a pair.
static int transmit(transaction_t t, bool data, const uint8_t *p, uint32_t len)
{
    int e = pin(t, t.d->cfg.dc, data);
    while (!e && len) {
        uint32_t ms = left(t);
        if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
        uint32_t size = len < t.d->chunk ? len : t.d->chunk;
        xiaotai_spi_segment_t segment = {.tx = p, .bytes = size};
        e = t.d->spi->transfer(t.d->bus, &segment, 1, ms);
        p += size;
        len -= size;
    }
    return e;
}
static int command(transaction_t t, uint8_t cmd, const uint8_t *p, uint32_t len)
{
    int e = transmit(t, false, &cmd, 1);
    return e || !len ? e : transmit(t, true, p, len);
}
// §§7.4.5,9.1: RESX low >=10 us. Allow full sleep transition
// after either reset and in both directions across sleep.
static int reset(transaction_t t)
{
    uint32_t waits = (t.d->cfg.reset ? 121u : 0u) + 120u;
    if (left(t) <= waits) return XIAOTAI_ERR_TIMEOUT;
    int e = 0;
    if (t.d->cfg.reset) {
        bool pulled_low = false, released = false;
        e = pin(t, t.d->cfg.reset, false);
        if (!e) {
            pulled_low = true;
            e = delay(t, 1);
        }
        if (!e) {
            e = pin(t, t.d->cfg.reset, true);
            if (!e) released = true;
        }
        if (!e) e = delay(t, 120);
        if (e && pulled_low && !released) {
            // Never leave a borrowed active-low RESX pin stuck low on mid-reset
            // timeout/error; attempt a bounded release and preserve the first error.
            (void)pin((transaction_t){t.d, CLEANUP_TIMEOUT_MS, xiaotai_time_us()},
                      t.d->cfg.reset, true);
        }
    }
    if (!e) e = command(t, 0x01, NULL, 0);
    return e ? e : delay(t, 120);
}
static int wake(transaction_t t)
{
    if (left(t) <= 120u) return XIAOTAI_ERR_TIMEOUT;
    const st7789_config_t *c = &t.d->cfg;
    uint8_t madctl = (c->mirror_y << 7) | (c->mirror_x << 6) | (c->swap_xy << 5) | (c->bgr << 3);
    uint8_t format = 0x55;
    int e = command(t, 0x11, NULL, 0);
    if (!e) e = delay(t, 120);
    if (!e) e = command(t, 0x36, &madctl, 1);
    if (!e) e = command(t, 0x3a, &format, 1);
    if (!e) e = command(t, c->invert ? 0x21 : 0x20, NULL, 0);
    if (!e) e = command(t, 0x29, NULL, 0);
    // DISPON and reset do not guarantee initialized GRAM.
    if (!e && t.d->frame_ready) e = light(t, true);
    return e;
}
static int stop(transaction_t t)
{
    if (left(t) <= 120u) return XIAOTAI_ERR_TIMEOUT;
    int e = light(t, false);
    if (!e) e = command(t, 0x28, NULL, 0);
    if (!e) e = command(t, 0x10, NULL, 0);
    return e ? e : delay(t, 120);
}

static int enter(st7789_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    return atomic_exchange(&d->busy, true) ? XIAOTAI_ERR_BUSY : 0;
}
static int leave(st7789_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}
static int finish(transaction_t t, int e, bool awake, bool close)
{
    st7789_t *d = t.d;
    if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    if (close || e) d->frame_ready = false;
    if (e) {
        // A failed transfer may have committed. Only close can recover.
        // A zero-time poll cannot drive some virtual outputs (e.g. I2C expander).
        // Give backlight inhibit a short bounded cleanup attempt, preserving e.
        d->fault = true;
        (void)light((transaction_t){d, CLEANUP_TIMEOUT_MS, xiaotai_time_us()}, false);
    } else {
        d->awake = awake;
        d->fault = false;
        if (close) d->bus = NULL;
    }
    return leave(d, e);
}
static bool supports(const xiaotai_chip_cap_t *c, uint32_t id, size_t size, uint32_t limit)
{
    return c && c->struct_size >= sizeof(*c) && c->id == id && c->major == 1 && c->ops &&
           c->ops_size >= size && c->limit >= limit;
}
static bool fits(uint32_t x, uint32_t w, uint32_t limit) { return w && x < limit && w <= limit - x; }
static int open_panel(st7789_t *d, xiaotai_chip_query_t query, xiaotai_spi_t *bus, const st7789_config_t *c,
                      uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (d->bus) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (!query || !bus || !c || !c->dc || c->dc == c->reset || c->dc == c->light ||
        (c->light && (c->light == c->reset || c->pwm)) ||
        (c->pwm ? (!c->hz || !c->brightness_ppm || c->brightness_ppm > 1000000)
                : (c->hz || c->brightness_ppm)) ||
        !fits(c->swap_xy ? c->row : c->col, c->width, 240) ||
        !fits(c->swap_xy ? c->col : c->row, c->height, 320))
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_chip_cap_t *s = query(XIAOTAI_CHIP_SPI), *g = query(XIAOTAI_CHIP_GPIO),
                             *p = c->pwm ? query(XIAOTAI_CHIP_PWM) : NULL;
    if (!supports(s, XIAOTAI_CHIP_SPI, sizeof(*d->spi), 4) ||
        !supports(g, XIAOTAI_CHIP_GPIO, sizeof(*d->gpio), 0) ||
        (c->pwm && !supports(p, XIAOTAI_CHIP_PWM, sizeof(*d->pwm), c->hz)))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_spi_ops_t *spi = s->ops;
    const xiaotai_gpio_ops_t *gpio = g->ops;
    const xiaotai_pwm_ops_t *pwm = p ? p->ops : NULL;
    if (!spi->transfer || !gpio->write || (pwm && !pwm->set))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    // Refuse before taking ownership or touching hardware if mandatory waits cannot fit.
    uint32_t waits = (c->reset ? 121u : 0u) + 120u + 120u;
    if (left(t) <= waits) return leave(d, XIAOTAI_ERR_TIMEOUT);
    d->spi = spi;
    d->gpio = gpio;
    d->pwm = pwm;
    d->chunk = s->limit & ~1u;
    d->cfg = *c;
    d->bus = bus;
    e = light(t, false);
    if (!e) e = reset(t);
    if (!e) e = wake(t);
    return finish(t, e, true, false);
}
const st7789_driver_t st7789_driver = {"ST7789", open_panel};

int st7789_frame_ready(st7789_t *d, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus || d->fault || !d->awake) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (d->frame_ready) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    e = light(t, true);
    if (!e) d->frame_ready = true;
    return finish(t, e, true, false);
}

int st7789_power(st7789_t *d, bool awake, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus || d->fault) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (d->awake == awake) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (left(t) <= 120u) return leave(d, XIAOTAI_ERR_TIMEOUT);
    return finish(t, awake ? wake(t) : stop(t), awake, false);
}
int st7789_close(st7789_t *d, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (d->fault) {
        // Last sleep/reset command and RESX state unknown. Wait out any
        // outstanding transition, then restore sleep-in/display-off defaults.
        uint32_t waits = 120u + (d->cfg.reset ? 121u : 0u) + 120u;
        if (left(t) <= waits) return leave(d, XIAOTAI_ERR_TIMEOUT);
        e = light(t, false);
        if (!e) e = delay(t, 120);
        if (!e) e = reset(t);
    } else if (d->awake) {
        if (left(t) <= 120u) return leave(d, XIAOTAI_ERR_TIMEOUT);
        e = stop(t);
    }
    return finish(t, e, false, true);
}

static int range(transaction_t t, uint8_t cmd, uint32_t start, uint32_t count)
{
    uint32_t end = start + count - 1;
    uint8_t bytes[] = {start >> 8, start, end >> 8, end};
    return command(t, cmd, bytes, 4);
}
int st7789_write(st7789_t *d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *pixels,
                 size_t bytes, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus || d->fault || !d->awake) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    const st7789_config_t *c = &d->cfg;
    if (!pixels || !fits(x, w, c->swap_xy ? c->height : c->width) ||
        !fits(y, h, c->swap_xy ? c->width : c->height) || bytes != 2u * w * h)
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    transaction_t t = {d, ms, xiaotai_time_us()};
    e = range(t, 0x2a, x + c->col, w);
    if (!e) e = range(t, 0x2b, y + c->row, h);
    if (!e) e = command(t, 0x2c, pixels, (uint32_t)bytes);
    return finish(t, e, true, false);
}
