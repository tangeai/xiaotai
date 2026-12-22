// SPDX-License-Identifier: MIT
#include "ft6336.h"
#include "xiaotai/port/os.h"
#include <stddef.h>

typedef struct {
    uint32_t ms;
    int64_t start;
} budget_t;

static uint32_t left(budget_t b)
{
    if (!b.ms || b.ms == UINT32_MAX)
        return b.ms;
    uint64_t elapsed = (xiaotai_time_us() - b.start) / 1000;
    return elapsed >= b.ms ? 0 : b.ms - elapsed;
}
static bool expired(budget_t b) { return b.ms && !left(b); }
static int wait_until(budget_t b, int64_t end)
{
    for (;;) {
        int64_t us = end - xiaotai_time_us();
        if (us <= 0)
            return expired(b) ? XIAOTAI_ERR_TIMEOUT : 0;
        uint32_t delay = (us + 999) / 1000;
        if (left(b) <= delay)
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(delay);
    }
}
static int finish(ft6336_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}
static int fetch(ft6336_t *d, budget_t b, uint8_t reg, uint8_t *out, uint32_t n)
{
    uint32_t ms = left(b);
    if (b.ms && !ms)
        return XIAOTAI_ERR_TIMEOUT;
    int e = d->i2c->transfer(d->bus, d->cfg.address, &reg, 1, out, n, ms);
    return !e && expired(b) ? XIAOTAI_ERR_TIMEOUT : e;
}

// FT6336U/G v1.0 §3.5. Even a failed write may have asserted reset.
// Keep the recovery obligation until a timed release actually succeeds.
static int release_reset(ft6336_t *d, budget_t b)
{
    int e = wait_until(b, d->low_since + 10000);
    if (e)
        return e;
    uint32_t ms = left(b);
    if (b.ms && !ms)
        return XIAOTAI_ERR_TIMEOUT;
    e = d->gpio->write(d->cfg.reset, 1, ms);
    if (!e)
        d->held = false;
    return e;
}
static int identify(ft6336_t *d, budget_t b)
{
    if (d->cfg.reset) {
        uint32_t ms = left(b);
        if (ms <= 310)
            return XIAOTAI_ERR_TIMEOUT;
        int e = d->gpio->write(d->cfg.reset, 0, ms);
        d->held = true;
        d->low_since = xiaotai_time_us();
        if (!e)
            e = release_reset(d, b);
        if (!e)
            e = wait_until(b, xiaotai_time_us() + 300000);
        if (e)
            return e;
    }
    // Assembly selects the model. A3 is shared, A6 is firmware and A8
    // varies by module. A0 is not established for the target assemblies.
    uint8_t chip, firmware, vendor, mode;
    int e = fetch(d, b, 0xa3, &chip, 1);
    if (!e)
        e = fetch(d, b, 0xa6, &firmware, 1);
    if (!e)
        e = fetch(d, b, 0xa8, &vendor, 1);
    if (!e)
        e = fetch(d, b, 0x00, &mode, 1);
    if (e)
        return e;
    if (chip != 0x64 || mode != 0 || !firmware || firmware == 0xff || !vendor || vendor == 0xff)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    return 0;
}
static void edge(void *ctx, uint32_t level, uint64_t stamp)
{
    (void)level;
    (void)stamp;
    ft6336_t *d = ctx;
    atomic_store(&d->pending, true);
}
bool ft6336_pending(const ft6336_t *d) { return d && atomic_load(&d->pending); }

static int cleanup(ft6336_t *d, budget_t b)
{
    d->ready = false;
    if (d->subscribed) {
        int e = d->gpio->unsubscribe(d->cfg.irq, left(b));
        if (e)
            return e;
        d->subscribed = false;
    }
    atomic_store(&d->pending, false);
    if (d->held)
        return release_reset(d, b);
    return 0;
}
int ft6336_close(ft6336_t *d, uint32_t ms)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    return finish(d, cleanup(d, (budget_t){ms, xiaotai_time_us()}));
}
static bool valid(const xiaotai_chip_cap_t *c, uint32_t id, size_t size)
{
    return c && c->struct_size >= sizeof(*c) && c->id == id && c->major == 1 && c->ops &&
           c->ops_size >= size;
}
static bool axis(uint32_t origin, uint32_t span, uint32_t size)
{
    return span >= 2 && span <= 4096 && origin <= 4096 - span && size >= 2 && size <= 65536;
}
static int open_touch(ft6336_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const ft6336_config_t *c, uint32_t ms)
{
    if (!d || !bus || !query || !c || c->address != 0x38 || (c->irq && c->irq == c->reset) ||
        !axis(c->left, c->span_x, c->width) || !axis(c->top, c->span_y, c->height))
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    if (d->ready || d->held || d->subscribed)
        return finish(d, XIAOTAI_ERR_INVALID_STATE);
    budget_t b = {ms, xiaotai_time_us()};
    const xiaotai_chip_cap_t *i = query(XIAOTAI_CHIP_I2C);
    if (!valid(i, XIAOTAI_CHIP_I2C, sizeof(*d->i2c)) || i->limit < 14)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->i2c = i->ops;
    if (!d->i2c->transfer)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    if (c->reset || c->irq) {
        const xiaotai_chip_cap_t *g = query(XIAOTAI_CHIP_GPIO);
        if (!valid(g, XIAOTAI_CHIP_GPIO, sizeof(*d->gpio)))
            return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
        d->gpio = g->ops;
        if ((c->reset && !d->gpio->write) || (c->irq && (!(g->features & XIAOTAI_GPIO_TASK) ||
                                                         !d->gpio->subscribe || !d->gpio->unsubscribe)))
            return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    }
    d->cfg = *c;
    d->bus = bus;
    int e = identify(d, b);
    if (!e && c->irq) {
        e = d->gpio->subscribe(c->irq, XIAOTAI_GPIO_FALLING, XIAOTAI_GPIO_TASK, edge, d);
        if (!e) {
            d->subscribed = true;
            atomic_store(&d->pending, true);
        }
    }
    if (!e && expired(b))
        e = XIAOTAI_ERR_TIMEOUT;
    if (e) {
        int rollback = cleanup(d, b);
        return finish(d, rollback ? rollback : e);
    }
    d->ready = true;
    return finish(d, 0);
}
const ft6336_driver_t ft6336_driver = {"FT6336", open_touch};

static uint32_t scale(uint32_t offset, uint32_t span, uint32_t size, bool mirror)
{
    uint32_t v = (offset * (size - 1) + (span - 1) / 2) / (span - 1);
    return mirror ? size - 1 - v : v;
}
static int decode(const ft6336_config_t *c, const uint8_t *raw, ft6336_frame_t *f)
{
    if (raw[0] > 2)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    f->count = raw[0];
    for (unsigned i = 0; i < f->count; i++) {
        const uint8_t *p = raw + 1 + 6 * i;
        unsigned event = p[0] >> 6, id = p[2] >> 4;
        uint32_t x = (((p[0] & 15) << 8) | p[1]) - c->left;
        uint32_t y = (((p[2] & 15) << 8) | p[3]) - c->top;
        if ((p[0] & 0x30) || event > FT6336_CONTACT || id > 1 || (i && id == f->points[0].id) ||
            x >= c->span_x || y >= c->span_y)
            return XIAOTAI_ERR_INVALID_RESPONSE;
        x = scale(x, c->span_x, c->width, c->mirror_x);
        y = scale(y, c->span_y, c->height, c->mirror_y);
        f->points[i] =
            (ft6336_point_t){c->swap_xy ? y : x, c->swap_xy ? x : y, id, (enum ft6336_event)event};
        if (event != FT6336_UP)
            f->active++;
    }
    return 0;
}
int ft6336_read(ft6336_t *d, ft6336_frame_t *out, uint32_t ms)
{
    if (!d || !out)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    if (!d->ready)
        return finish(d, XIAOTAI_ERR_INVALID_STATE);
    budget_t b = {ms, xiaotai_time_us()};
    // Consume before I/O so an edge during the transaction remains pending.
    atomic_exchange(&d->pending, false);
    uint8_t raw[13];
    ft6336_frame_t f = {0};
    int e = fetch(d, b, 2, raw, sizeof raw);
    if (!e)
        e = decode(&d->cfg, raw, &f);
    if (!e && expired(b))
        e = XIAOTAI_ERR_TIMEOUT;
    if (!e)
        *out = f;
    else if (d->subscribed)
        atomic_store(&d->pending, true);
    return finish(d, e);
}
