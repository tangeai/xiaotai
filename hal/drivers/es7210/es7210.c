// SPDX-License-Identifier: MIT
#include "es7210.h"
#include "xiaotai/port/os.h"

typedef struct {
    es7210_t *d;
    uint32_t ms;
    int64_t start;
} transaction_t;

static uint32_t remaining(transaction_t t)
{
    if (t.ms == UINT32_MAX)
        return t.ms;
    uint64_t used = (xiaotai_time_us() - t.start) / 1000;
    return used >= t.ms ? 0 : t.ms - used;
}
static int transfer(transaction_t t, uint8_t reg, uint8_t value, uint8_t *rx)
{
    uint8_t tx[] = {reg, value};
    uint32_t ms = remaining(t);
    if (t.ms && !ms)
        return XIAOTAI_ERR_TIMEOUT;
    es7210_t *d = t.d;
    int e = d->ops->transfer(d->bus, d->address, tx, rx ? 1 : 2, rx, rx ? 1 : 0, ms);
    return t.ms && !remaining(t) ? XIAOTAI_ERR_TIMEOUT : e;
}
static int put(transaction_t t, uint8_t reg, uint8_t value) { return transfer(t, reg, value, NULL); }
static int leave(es7210_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}
static int enter(es7210_t *d)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    return d->active ? 0 : leave(d, XIAOTAI_ERR_INVALID_STATE);
}

typedef struct {
    uint8_t reg, value;
} setting_t;
// Try every independent isolation step even after errors. Once the original
// budget expires, switch to one short bounded cleanup budget so real I2C
// ports do not fail immediately with timeout_ms == 0. Retain bus for retry.
static int isolate(transaction_t t, bool rollback)
{
    static const uint32_t cleanup_ms = 10U;
    t.d->active = false;
    static const setting_t off[] = {{0x14, 3},   {0x15, 3},   {0x12, 0x30}, {0, 0x32},
                                    {0x4b, 255}, {0x4c, 255}, {0x40, 0xc0}, {1, 0x7f}};
    int first = 0;
    bool fallback = false;
    for (unsigned i = 0; i < sizeof off / sizeof *off; i++) {
        if ((t.ms || rollback) && !remaining(t)) {
            if (t.ms && !first)
                first = XIAOTAI_ERR_TIMEOUT;
            if (fallback)
                break;
            fallback = true;
            t = (transaction_t){t.d, cleanup_ms, xiaotai_time_us()};
        }
        int e = put(t, off[i].reg, off[i].value);
        if (!first)
            first = e;
    }
    return first;
}

static int code(int half)
{
    if (half >= 0 && half <= 66 && half % 6 == 0)
        return half / 6;
    if (half == 69 || half == 72 || half == 75)
        return 12 + (half - 69) / 3;
    return -1;
}
static bool valid(const int *g)
{
    if (!g)
        return false;
    for (unsigned i = 0; i < 4; i++)
        if (code(g[i]) < 0)
            return false;
    return true;
}
static uint8_t pga(unsigned mask, unsigned i, int half) { return (mask & (1u << i) ? 16 : 0) | code(half); }
// Each disabled input powers down its own PGA/modulator and holds reset.
// Shared reference and bias can stop only if both inputs are disabled.
static uint8_t power(unsigned pair)
{
    static const uint8_t pd[] = {255, 0x2a, 0x15, 0};
    return pd[pair & 3];
}

static int configure(transaction_t t, const es7210_config_t *c)
{
    unsigned mask = c->mask;
    // Rev 21 pp. 12-16,21-25. Slave, 256fs external clock, OSR 32.
    // Reset registers then release register reset while digital stays held.
    const setting_t setup[] = {{0, 0x36},
                               {0, 0x32},
                               {0x14, 3},
                               {0x15, 3},
                               {1, 0x20},
                               {2, 0xc1},
                               {7, 32},
                               {8, 0x10},
                               {0x11, 0x60},
                               {0x12, c->format == ES7210_I2S ? 0 : 2},
                               {0x40, 0x43},
                               {0x43, pga(mask, 0, c->gain_half_db[0])},
                               {0x44, pga(mask, 1, c->gain_half_db[1])},
                               {0x45, pga(mask, 2, c->gain_half_db[2])},
                               {0x46, pga(mask, 3, c->gain_half_db[3])},
                               {0x4b, power(mask)},
                               {0x4c, power(mask >> 2)},
                               {0, 0x71},
                               {0, 0x41}};
    for (unsigned i = 0; i < sizeof setup / sizeof *setup; i++) {
        int e = put(t, setup[i].reg, setup[i].value);
        if (e)
            return e;
    }
    // Both default 0x40 timers count 16 LRCK periods per step.
    if (remaining(t) <= 130)
        return XIAOTAI_ERR_TIMEOUT;
    xiaotai_delay_ms(130);
    return remaining(t) ? 0 : XIAOTAI_ERR_TIMEOUT;
}

static int start(es7210_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus, const es7210_config_t *c,
                 uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (!d || !query || !bus || !c)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    if (d->bus)
        return leave(d, XIAOTAI_ERR_BUSY);
    if (c->address < 0x40 || c->address > 0x43 || c->rate_hz != 16000 || c->mclk_hz != 4096000 ||
        c->bits != 16 || !c->mask || c->mask > 15 || !valid(c->gain_half_db) ||
        !((c->format == ES7210_I2S && c->sclk_hz == 512000) ||
          (c->format == ES7210_TDM_I2S && c->sclk_hz == 1024000)))
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    if (ms <= 130)
        return leave(d, XIAOTAI_ERR_TIMEOUT);
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof *cap || cap->id != XIAOTAI_CHIP_I2C || cap->major != 1 ||
        !cap->ops || cap->ops_size < sizeof *d->ops || cap->limit < 2 ||
        !((const xiaotai_i2c_ops_t *)cap->ops)->transfer)
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->ops = cap->ops;
    d->bus = bus;
    d->address = c->address;
    uint8_t id[3] = {0};
    for (unsigned i = 0; i < 3; i++) {
        int e = transfer(t, 0x3d + i, 0, &id[i]);
        if (e || (i == 0 && id[i] != 0x72) || (i == 1 && id[i] != 0x10)) {
            d->bus = NULL;
            return leave(d, e ? e : XIAOTAI_ERR_NOT_FOUND);
        }
    }
    int e = configure(t, c);
    if (e)
        isolate(t, true);
    else {
        d->cfg = *c;
        d->version = id[2];
        d->active = d->muted = true;
    }
    return leave(d, e);
}
const es7210_driver_t es7210_driver = {"ES7210", start};

// Include the failed write in rollback: an error does not imply no effect.
static int replace(transaction_t t, unsigned base, unsigned count, const uint8_t *old, const uint8_t *next)
{
    for (unsigned i = 0; i < count; i++) {
        int e = put(t, base + i, next[i]);
        if (!e)
            continue;
        for (unsigned j = i + 1; j > 0; j--) {
            if (put(t, base + j - 1, old[j - 1])) {
                isolate(t, true);
                break;
            }
        }
        return e;
    }
    return 0;
}
int es7210_gain(es7210_t *d, const int g[4], uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    int e = enter(d);
    if (e)
        return e;
    if (!valid(g))
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    uint8_t old[4], next[4];
    for (unsigned i = 0; i < 4; i++) {
        old[i] = pga(d->cfg.mask, i, d->cfg.gain_half_db[i]);
        next[i] = pga(d->cfg.mask, i, g[i]);
    }
    e = replace(t, 0x43, 4, old, next);
    if (!e)
        for (unsigned i = 0; i < 4; i++)
            d->cfg.gain_half_db[i] = g[i];
    return leave(d, e);
}
int es7210_mute(es7210_t *d, bool mute, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    int e = enter(d);
    if (e)
        return e;
    if (d->muted != mute) {
        static const uint8_t pair[2][2] = {{0, 0}, {3, 3}};
        e = replace(t, 0x14, 2, pair[d->muted], pair[mute]);
        if (!e)
            d->muted = mute;
    }
    return leave(d, e);
}
int es7210_standby(es7210_t *d, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    int e = enter(d);
    if (e)
        return e;
    return leave(d, isolate(t, false));
}
int es7210_close(es7210_t *d, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true))
        return XIAOTAI_ERR_BUSY;
    int e = d->bus ? isolate(t, false) : 0;
    if (!e) {
        d->bus = NULL;
        d->ops = NULL;
    }
    return leave(d, e);
}
