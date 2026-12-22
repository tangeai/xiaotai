// SPDX-License-Identifier: MIT
#include "gt911.h"
#include "xiaotai/port/os.h"
#include <stddef.h>

// Goodix GT911 Programming Guide Rev.00, pp.14-16, 24-25.
enum { INFO = 0x8140, STATUS = 0x814e, POINTS = 0x814f, POINT_BYTES = 8 };
typedef struct {
    int64_t start;
    uint32_t ms;
} budget_t;

static uint32_t remaining(budget_t b)
{
    if (!b.ms || b.ms == UINT32_MAX)
        return b.ms;
    uint64_t elapsed = (xiaotai_time_us() - b.start) / 1000;
    return elapsed >= b.ms ? 0 : b.ms - elapsed;
}
static int finish(gt911_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}
static uint32_t le16(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8); }

// Addresses are big endian. The only write is a zero to clear ready.
static int transfer(gt911_t *d, budget_t b, uint16_t reg, uint8_t *rx, uint32_t len)
{
    uint8_t tx[] = {(uint8_t)(reg >> 8), (uint8_t)reg, 0};
    uint32_t ms = remaining(b);
    if (b.ms && !ms)
        return XIAOTAI_ERR_TIMEOUT;
    int e = d->i2c->transfer(d->bus, d->cfg.address, tx, len ? 2 : 3, rx, len, ms);
    return !e && b.ms && !remaining(b) ? XIAOTAI_ERR_TIMEOUT : e;
}
static int identify(gt911_t *d, budget_t b)
{
    // Wait at least 50 ms from INT release even if the port rounds sleeps down.
    int64_t us;
    while ((us = b.start + 50000 - xiaotai_time_us()) > 0) {
        uint32_t delay = (us + 999) / 1000;
        if (remaining(b) <= delay)
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(delay);
    }
    uint8_t info[10];
    int e = transfer(d, b, INFO, info, sizeof info);
    if (e)
        return e;
    uint32_t x = le16(info + 6), y = le16(info + 8);
    if (info[0] != '9' || info[1] != '1' || info[2] != '1' || info[3] != 0 ||
        x < 2 || y < 2 || x == UINT16_MAX || y == UINT16_MAX)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    d->span_x = x;
    d->span_y = y;
    return 0;
}
static int open_touch(gt911_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const gt911_config_t *c, uint32_t ms)
{
    if (!d || !query || !bus || !c || (c->address != 0x5d && c->address != 0x14) ||
        c->width < 2 || c->width > 65536 || c->height < 2 || c->height > 65536)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    if (d->bus)
        return finish(d, XIAOTAI_ERR_INVALID_STATE);
    budget_t b = {xiaotai_time_us(), ms};
    const xiaotai_chip_cap_t *i = query(XIAOTAI_CHIP_I2C);
    if (!i || i->struct_size < sizeof(*i) || i->major != 1 || i->id != XIAOTAI_CHIP_I2C ||
        !i->ops || i->ops_size < sizeof(*d->i2c) || i->limit < 2 + POINT_BYTES * GT911_MAX_POINTS)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->i2c = i->ops;
    if (!d->i2c->transfer)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->bus = bus;
    d->cfg = *c;
    int e = identify(d, b);
    if (e)
        d->bus = NULL;
    return finish(d, e);
}
const gt911_driver_t gt911_driver = {"GT911", open_touch};

int gt911_close(gt911_t *d, uint32_t ms)
{
    (void)ms;
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    d->bus = NULL;
    return finish(d, 0);
}
static uint32_t scale(uint32_t raw, uint32_t span, uint32_t size, bool mirror)
{
    uint32_t v = (raw * (size - 1) + (span - 1) / 2) / (span - 1);
    return mirror ? size - 1 - v : v;
}
static int decode(const gt911_t *d, const uint8_t *p, gt911_frame_t *f)
{
    uint32_t ids = 0;
    const gt911_config_t *c = &d->cfg;
    for (unsigned i = 0; i < f->count; i++, p += POINT_BYTES) {
        uint32_t id = p[0], x = le16(p + 1), y = le16(p + 3);
        if (id > 15 || (ids & (1u << id)) || x >= d->span_x || y >= d->span_y)
            return XIAOTAI_ERR_INVALID_RESPONSE;
        ids |= 1u << id;
        x = scale(x, d->span_x, c->width, c->mirror_x);
        y = scale(y, d->span_y, c->height, c->mirror_y);
        f->points[i] = (gt911_point_t){c->swap_xy ? y : x, c->swap_xy ? x : y, id, le16(p + 5)};
    }
    return 0;
}
int gt911_read(gt911_t *d, gt911_frame_t *out, uint32_t ms)
{
    if (!d || !out)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    if (!d->bus)
        return finish(d, XIAOTAI_ERR_INVALID_STATE);
    budget_t b = {xiaotai_time_us(), ms};
    uint8_t status, points[POINT_BYTES * GT911_MAX_POINTS];
    gt911_frame_t f = {0};
    int e = transfer(d, b, STATUS, &status, 1);
    if (e)
        return finish(d, e);
    if (status & 0x80) {
        f.ready = true;
        f.count = status & 15;
        // Finger-only profile: discard large-area, proximity and key reports.
        if ((status & 0x70) || f.count > GT911_MAX_POINTS)
            e = XIAOTAI_ERR_INVALID_RESPONSE;
        else if (f.count) {
            e = transfer(d, b, POINTS, points, POINT_BYTES * f.count);
            if (e)
                return finish(d, e); // leave unread data available for retry
            e = decode(d, points, &f);
        }
        // Even malformed ready frames must be retired or polling can stall.
        int ack = transfer(d, b, STATUS, NULL, 0);
        if (ack)
            return finish(d, ack);
    }
    if (!e)
        *out = f;
    return finish(d, e);
}
