// SPDX-License-Identifier: MIT
#include "st7735.h"
#include "xiaotai/port/os.h"

typedef struct {
    st7735_t *d;
    uint32_t ms;
    int64_t start;
} transaction_t;

static uint32_t left(transaction_t t)
{
    if (!t.ms || t.ms == UINT32_MAX) return t.ms;
    uint64_t elapsed = (xiaotai_time_us() - t.start) / 1000;
    return elapsed >= t.ms ? 0 : t.ms - elapsed;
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
    if (!ms) return XIAOTAI_ERR_TIMEOUT;
    return t.d->gpio->write(p, high, ms);
}
// ST7735S V1.1, four-wire serial pause at byte boundaries. Keep RGB565
// pairs intact even when the transfer limit is odd.
static int transmit(transaction_t t, bool data, const uint8_t *p, uint32_t len)
{
    int e = pin(t, t.d->cfg.dc, data);
    while (!e && len) {
        uint32_t ms = left(t);
        if (!ms) return XIAOTAI_ERR_TIMEOUT;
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
    int e = command(t, 0x01, NULL, 0);
    return e ? e : delay(t, 120);
}

static bool landscape(const st7735_config_t *c)
{
    return c->rotation == 90 || c->rotation == 270;
}

static int wake(transaction_t t)
{
    // Sitronix ST7735S V1.1 sections 10.1 and 10.2. Normal mode profile:
    // FRMCTR1 (162 lines), PWCTR1-3 and VMCTR1 use reset values.
    // Gamma is a reference curve, not a per-glass calibration.
    static const struct {
        uint8_t cmd, len, data[16];
    } profile[] = {
        {0xb1, 3, {0x05, 0x3a, 0x3a}},
        {0xc0, 3, {0xa8, 0x08, 0x84}},
        {0xc1, 1, {0xc0}},
        {0xc2, 2, {0x0a, 0x00}},
        {0xc5, 1, {0x05}},
        {0xe0, 16, {0x02, 0x1c, 0x07, 0x12, 0x37, 0x32, 0x29, 0x2d,
                    0x29, 0x25, 0x2b, 0x39, 0x00, 0x01, 0x03, 0x10}},
        {0xe1, 16, {0x03, 0x1d, 0x07, 0x06, 0x2e, 0x2c, 0x29, 0x2d,
                    0x2e, 0x2e, 0x37, 0x3f, 0x00, 0x00, 0x02, 0x10}},
    };
    static const uint8_t orientation[] = {0, 0x60, 0xc0, 0xa0};
    const st7735_config_t *c = &t.d->cfg;
    uint8_t madctl = orientation[c->rotation / 90] | (c->bgr << 3);
    uint8_t format = 0x05;
    int e = command(t, 0x11, NULL, 0);
    if (!e) e = delay(t, 120);
    for (size_t i = 0; !e && i < sizeof(profile) / sizeof(*profile); ++i)
        e = command(t, profile[i].cmd, profile[i].data, profile[i].len);
    if (!e) e = command(t, 0x36, &madctl, 1);
    if (!e) e = command(t, 0x3a, &format, 1);
    if (!e) e = command(t, c->invert ? 0x21 : 0x20, NULL, 0);
    if (!e) e = command(t, 0x29, NULL, 0);
    return e;
}

static int stop(transaction_t t)
{
    int e = command(t, 0x28, NULL, 0);
    if (!e) e = command(t, 0x10, NULL, 0);
    return e ? e : delay(t, 120);
}

static int enter(st7735_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    return atomic_exchange(&d->busy, true) ? XIAOTAI_ERR_BUSY : 0;
}
static int leave(st7735_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}
// Once panel shutdown and CS release succeed, retire the output ops.
// A retained bus without GPIO ops is release-only: a failed close may
// already have removed the device, making even SWRESET impossible.

static int finish(transaction_t t, int e, st7735_state_t state)
{
    if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    t.d->state = e ? ST7735_CLOSE_ONLY : state;
    return leave(t.d, e);
}

// Caller holds busy. A failed transfer may have committed a sleep change.
// Wait it out before SWRESET. Once SPI close starts only close may be retried.
static int shutdown_panel(transaction_t t)
{
    st7735_t *d = t.d;
    int e = 0;
    if (d->state == ST7735_ACTIVE) {
        e = stop(t);
    } else if (d->state == ST7735_CLOSE_ONLY && d->gpio) {
        if (left(t) <= 240) e = XIAOTAI_ERR_TIMEOUT;
        if (!e) e = delay(t, 120);
        if (!e) e = reset(t);
    }
    if (!e) {
        d->gpio = NULL;
        e = d->spi->close(d->bus);
        if (!e) d->bus = NULL;
    }
    d->state = e ? ST7735_CLOSE_ONLY : ST7735_CLOSED;
    return !e && expired(t) ? XIAOTAI_ERR_TIMEOUT : e;
}

static bool supports(const xiaotai_chip_cap_t *c, uint32_t id, size_t size, uint32_t limit)
{
    return c && c->struct_size >= sizeof(*c) && c->id == id && c->major == 1 && c->ops &&
           c->ops_size >= size && c->limit >= limit;
}
static bool fits(uint32_t x, uint32_t w, uint32_t limit) { return w && x < limit && w <= limit - x; }
static int open_panel(st7735_t *d, xiaotai_chip_query_t query, const st7735_config_t *c,
                      uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (d->state != ST7735_CLOSED) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (!query || !c || !c->dc || c->cs == XIAOTAI_SPI_CS_EXTERNAL || c->spi_hz > 10000000 ||
        c->rotation > 270 || c->rotation % 90 ||
        !((c->width == 80 && c->height == 160) ||
          (c->width == 128 && (c->height == 128 || c->height == 160))) ||
        !fits(landscape(c) ? c->row : c->col, c->width, 132) ||
        !fits(landscape(c) ? c->col : c->row, c->height, 162))
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_chip_cap_t *s = query(XIAOTAI_CHIP_SPI), *g = query(XIAOTAI_CHIP_GPIO);
    if (!supports(s, XIAOTAI_CHIP_SPI, sizeof(*d->spi), 2) ||
        !supports(g, XIAOTAI_CHIP_GPIO, sizeof(*d->gpio), 0))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_spi_ops_t *spi = s->ops;
    const xiaotai_gpio_ops_t *gpio = g->ops;
    if (!spi->open || !spi->transfer || !spi->close || !gpio->write)
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    if (left(t) <= 240) return leave(d, XIAOTAI_ERR_TIMEOUT);
    xiaotai_spi_t *bus = NULL;
    e = spi->open(c->controller, c->cs, 0, c->spi_hz ? c->spi_hz : 10000000, &bus);
    if (e || !bus) return leave(d, e ? e : XIAOTAI_ERR_INVALID_RESPONSE);
    d->bus = bus;
    d->cfg = *c;
    d->spi = spi;
    d->gpio = gpio;
    d->chunk = s->limit & ~1u;
    e = reset(t);
    if (!e) e = wake(t);
    if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    if (e) {
        d->state = ST7735_CLOSE_ONLY;
        shutdown_panel(t); // preserve first error even if rollback fails
    } else {
        d->state = ST7735_ACTIVE;
    }
    return leave(d, e);
}
const st7735_driver_t st7735_driver = {"ST7735", open_panel};
const st7735_driver_t st7735s_driver = {"ST7735S", open_panel};

int st7735_invert(st7735_t *d, bool invert, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (d->state != ST7735_ACTIVE) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    transaction_t t = {d, ms, xiaotai_time_us()};
    e = command(t, invert ? 0x21 : 0x20, NULL, 0);
    if (!e) d->cfg.invert = invert;
    return finish(t, e, ST7735_ACTIVE);
}

int st7735_power(st7735_t *d, bool awake, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (d->state != ST7735_ACTIVE && d->state != ST7735_SLEEP)
        return leave(d, XIAOTAI_ERR_INVALID_STATE);
    st7735_state_t next = awake ? ST7735_ACTIVE : ST7735_SLEEP;
    if (d->state == next) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    return finish(t, awake ? wake(t) : stop(t), next);
}

int st7735_close(st7735_t *d, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (d->state == ST7735_CLOSED) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    return leave(d, shutdown_panel(t));
}

static int range(transaction_t t, uint8_t cmd, uint32_t start, uint32_t count)
{
    uint32_t end = start + count - 1;
    uint8_t bytes[] = {start >> 8, start, end >> 8, end};
    return command(t, cmd, bytes, 4);
}
int st7735_write(st7735_t *d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *pixels,
                   size_t bytes, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (d->state != ST7735_ACTIVE) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    const st7735_config_t *c = &d->cfg;
    if (!pixels || !fits(x, w, landscape(c) ? c->height : c->width) ||
        !fits(y, h, landscape(c) ? c->width : c->height) || bytes != 2u * w * h)
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    transaction_t t = {d, ms, xiaotai_time_us()};
    e = range(t, 0x2a, x + c->col, w);
    if (!e) e = range(t, 0x2b, y + c->row, h);
    if (!e) e = command(t, 0x2c, pixels, (uint32_t)bytes);
    return finish(t, e, ST7735_ACTIVE);
}
