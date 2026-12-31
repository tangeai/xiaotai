// SPDX-License-Identifier: MIT
#include "st7796.h"
#include "xiaotai/port/os.h"

enum { CLEANUP_TIMEOUT_MS = 10U };

typedef struct {
    st7796_t *d;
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
    int64_t start = xiaotai_time_us();
    for (;;) {
        int64_t us = 1000LL * ms - (xiaotai_time_us() - start);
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
static int reset(transaction_t t)
{
    uint32_t waits = (t.d->cfg.reset ? 130u : 0u) + 120u;
    if (left(t) <= waits) return XIAOTAI_ERR_TIMEOUT;
    int e = 0;
    if (t.d->cfg.reset) {
        bool pulled_low = false, released = false;
        e = pin(t, t.d->cfg.reset, false);
        if (!e) {
            pulled_low = true;
            e = delay(t, 10);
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

// ST7796S 9.3.23: bracket the extended registers with both CSCON keys.
// Power and gamma values match esp_lcd_st7796 1.5.0's SPI profile.
static int configure(transaction_t t)
{
    static const struct {
        uint8_t cmd, count, data[14];
    } init[] = {
        {0xf0, 1, {0xc3}}, {0xf0, 1, {0x96}},
        {0xb4, 1, {0x01}}, {0xb7, 1, {0xc6}},
        {0xe8, 8, {0x40, 0x8a, 0, 0, 0x29, 0x19, 0xa5, 0x33}},
        {0xc1, 1, {0x06}}, {0xc2, 1, {0xa7}}, {0xc5, 1, {0x18}},
        {0xe0, 14, {0xf0, 9, 11, 6, 4, 0x15, 0x2f, 0x54, 0x42, 0x3c, 0x17, 0x14, 0x18, 0x1b}},
        {0xe1, 14, {0xf0, 9, 11, 6, 4, 3, 0x2d, 0x43, 0x42, 0x3b, 0x16, 0x14, 0x17, 0x1b}},
        {0xf0, 1, {0x3c}}, {0xf0, 1, {0x69}}
    };
    for (size_t i = 0; i < sizeof(init) / sizeof(*init); ++i) {
        int e = command(t, init[i].cmd, init[i].data, init[i].count);
        if (e) return e;
    }
    return 0;
}
static int wake(transaction_t t, bool initial)
{
    if (left(t) <= 140u) return XIAOTAI_ERR_TIMEOUT;
    static const uint8_t rotation[] = {0, 0x60, 0xc0, 0xa0};
    const st7796_config_t *c = &t.d->cfg;
    uint8_t madctl = rotation[c->rotation / 90] ^ (c->mirror_y << 7) ^ (c->mirror_x << 6) ^ (c->bgr << 3);
    uint8_t format = 0x55;
    int e = command(t, 0x11, NULL, 0);
    if (!e) e = delay(t, 120);
    if (!e) e = command(t, 0x36, &madctl, 1);
    if (!e) e = command(t, 0x3a, &format, 1);
    if (!e && initial) e = configure(t);
    if (!e) e = command(t, c->invert ? 0x21 : 0x20, NULL, 0);
    if (!e) e = command(t, 0x29, NULL, 0);
    return e ? e : delay(t, 20);
}
static int stop(transaction_t t)
{
    if (left(t) <= 140u) return XIAOTAI_ERR_TIMEOUT;
    int e = command(t, 0x28, NULL, 0);
    if (!e) e = delay(t, 20);
    if (!e) e = command(t, 0x10, NULL, 0);
    return e ? e : delay(t, 120);
}

static int enter(st7796_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    return atomic_exchange(&d->busy, true) ? XIAOTAI_ERR_BUSY : 0;
}
static int leave(st7796_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}

static int finish(transaction_t t, int e, st7796_state_t next)
{
    if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    t.d->state = e ? ST7796_FAULT : next;
    return leave(t.d, e);
}

// A transfer error can occur after the command took effect. Wait out any
// reset/sleep transition before restoring sleep-in/display-off defaults.
static int shutdown(transaction_t t)
{
    st7796_t *d = t.d;
    int e = 0;
    if (d->state == ST7796_FAULT) {
        uint32_t waits = 120u + (d->cfg.reset ? 130u : 0u) + 120u;
        if (left(t) <= waits) return XIAOTAI_ERR_TIMEOUT;
        e = delay(t, 120);
        if (!e) e = reset(t);
    } else if (d->state == ST7796_ACTIVE) {
        if (left(t) <= 140u) return XIAOTAI_ERR_TIMEOUT;
        e = stop(t);
    }
    if (e) {
        d->state = ST7796_FAULT;
        return e;
    }
    // On close failure the port may already have removed the SPI device.
    d->state = ST7796_CLOSE_ONLY;
    e = d->spi->close(d->bus);
    if (!e) {
        d->bus = NULL;
        d->state = ST7796_CLOSED;
    }
    return !e && expired(t) ? XIAOTAI_ERR_TIMEOUT : e;
}
static bool valid(const xiaotai_chip_cap_t *cap, uint32_t id)
{
    return cap && cap->struct_size >= sizeof(*cap) && cap->id == id && cap->major == 1;
}
static int open_panel(st7796_t *d, xiaotai_chip_query_t query, const st7796_config_t *c, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (d->state != ST7796_CLOSED) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (!query || !c || !c->dc || c->dc == c->reset || c->cs == XIAOTAI_SPI_CS_EXTERNAL ||
        c->spi_hz > 10000000 || c->rotation > 270 || c->rotation % 90 ||
        c->width != (c->rotation % 180 ? 480u : 320u) ||
        c->height != (c->rotation % 180 ? 320u : 480u))
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    if (!valid(query(XIAOTAI_CHIP_DISCOVERY), XIAOTAI_CHIP_DISCOVERY))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_chip_cap_t *s = query(XIAOTAI_CHIP_SPI), *g = query(XIAOTAI_CHIP_GPIO);
    if (!valid(s, XIAOTAI_CHIP_SPI) || s->limit < 2 || !s->ops || s->ops_size < sizeof(*d->spi) ||
        !valid(g, XIAOTAI_CHIP_GPIO) || !g->ops || g->ops_size < sizeof(*d->gpio))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_spi_ops_t *spi = s->ops;
    const xiaotai_gpio_ops_t *gpio = g->ops;
    if (!spi->open || !spi->transfer || !spi->close || !gpio->write)
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    // Refuse before taking ownership if even the mandatory waits cannot fit.
    uint32_t waits = (c->reset ? 130u : 0u) + 120u + 120u + 20u;
    if (left(t) <= waits) return leave(d, XIAOTAI_ERR_TIMEOUT);
    xiaotai_spi_t *bus = NULL;
    e = spi->open(c->controller, c->cs, 0, c->spi_hz ? c->spi_hz : 10000000, &bus);
    if (e || !bus) return leave(d, e ? e : XIAOTAI_ERR_INVALID_RESPONSE);
    d->bus = bus;
    d->spi = spi;
    d->gpio = gpio;
    d->chunk = s->limit & ~1u;
    d->cfg = *c;
    e = reset(t);
    if (!e) e = wake(t, true);
    if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    if (e) {
        d->state = ST7796_FAULT;
        (void)shutdown(t); // preserve the first error, retain ownership if recovery failed
    } else d->state = ST7796_ACTIVE;
    return leave(d, e);
}
const st7796_driver_t st7796_driver = {"ST7796", open_panel};

int st7796_close(st7796_t *d, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (d->state == ST7796_CLOSED) return leave(d, 0);
    e = shutdown((transaction_t){d, ms, xiaotai_time_us()});
    return leave(d, e);
}
int st7796_power(st7796_t *d, bool awake, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (d->state != ST7796_ACTIVE && d->state != ST7796_SLEEP)
        return leave(d, XIAOTAI_ERR_INVALID_STATE);
    st7796_state_t next = awake ? ST7796_ACTIVE : ST7796_SLEEP;
    if (d->state == next) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    return finish(t, awake ? wake(t, false) : stop(t), next);
}
int st7796_invert(st7796_t *d, bool invert, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (d->state != ST7796_ACTIVE) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    transaction_t t = {d, ms, xiaotai_time_us()};
    e = command(t, invert ? 0x21 : 0x20, NULL, 0);
    if (!e) d->cfg.invert = invert;
    return finish(t, e, ST7796_ACTIVE);
}

static bool fits(uint32_t x, uint32_t w, uint32_t limit) { return w && x < limit && w <= limit - x; }
static int range(transaction_t t, uint8_t cmd, uint32_t start, uint32_t count)
{
    uint32_t end = start + count - 1;
    uint8_t bytes[] = {start >> 8, start, end >> 8, end};
    return command(t, cmd, bytes, 4);
}
int st7796_write(st7796_t *d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *pixels,
                   size_t bytes, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (d->state != ST7796_ACTIVE) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    const st7796_config_t *c = &d->cfg;
    if (!pixels || !fits(x, w, c->width) ||
        !fits(y, h, c->height) || bytes != 2u * w * h)
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    transaction_t t = {d, ms, xiaotai_time_us()};
    e = range(t, 0x2a, x, w);
    if (!e) e = range(t, 0x2b, y, h);
    if (!e) e = command(t, 0x2c, pixels, (uint32_t)bytes);
    return finish(t, e, ST7796_ACTIVE);
}
