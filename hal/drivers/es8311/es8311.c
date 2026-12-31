// SPDX-License-Identifier: MIT
#include "es8311.h"
#include "xiaotai/port/os.h"

typedef struct {
    es8311_t *d;
    uint32_t ms;
    int64_t start;
} transaction_t;

static uint32_t left(transaction_t t)
{
    if (!t.ms || t.ms == UINT32_MAX) return t.ms;
    uint64_t elapsed = (xiaotai_time_us() - t.start) / 1000;
    return elapsed >= t.ms ? 0 : t.ms - elapsed;
}

static int wait_ms(transaction_t t, uint32_t delay)
{
    if (delay >= left(t)) return XIAOTAI_ERR_TIMEOUT;
    xiaotai_delay_ms(delay);
    return left(t) ? 0 : XIAOTAI_ERR_TIMEOUT;
}

static int transfer(transaction_t t, uint8_t reg, uint8_t value, uint8_t *rx)
{
    es8311_t *d = t.d;
    uint8_t tx[] = {reg, value};
    uint32_t ms = left(t);
    if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
    int e = d->i2c->transfer(d->bus, d->cfg.address, tx, rx ? 1 : 2, rx, rx ? 1 : 0, ms);
    return t.ms && !left(t) ? XIAOTAI_ERR_TIMEOUT : e;
}

static int update(transaction_t t, uint8_t reg, uint8_t mask, uint8_t value)
{
    uint8_t old = 0;
    if (mask != 255) {
        int e = transfer(t, reg, 0, &old);
        if (e) return e;
    }
    return transfer(t, reg, (old & ~mask) | (value & mask), NULL);
}

static int amplifier(transaction_t t, bool enable)
{
    es8311_t *d = t.d;
    if (!d->cfg.pa) return 0;
    uint32_t ms = left(t);
    if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
    int e = d->gpio->write(d->cfg.pa, enable != d->cfg.active_low, ms);
    return t.ms && !left(t) ? XIAOTAI_ERR_TIMEOUT : e;
}

static int unlock(es8311_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}

// Even an error may follow a committed write. Only close may recover.
// Try both isolation paths; if the caller's deadline expired or lacks room
// for a real I2C/virtual-GPIO transaction, grant a short bounded budget.
static int finish(transaction_t t, int e)
{
    if (e) {
        static const uint32_t cleanup_ms = 10U;
        t.d->fault = true;
        if (left(t) < cleanup_ms) t = (transaction_t){t.d, cleanup_ms, xiaotai_time_us()};
        amplifier(t, false);
        if (left(t) < cleanup_ms) t = (transaction_t){t.d, cleanup_ms, xiaotai_time_us()};
        update(t, 0x31, 0x60, 0x60);
    }
    return unlock(t.d, e);
}

static int enter(es8311_t *d, bool adc)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->bus || d->fault) return unlock(d, XIAOTAI_ERR_INVALID_STATE);
    if (adc && d->cfg.mode != ES8311_BOTH) return unlock(d, XIAOTAI_ERR_NOT_SUPPORTED);
    return 0;
}

static bool supports(const xiaotai_chip_cap_t *c, uint32_t id, uint32_t size, uint32_t limit)
{
    return c && c->struct_size >= sizeof(*c) && c->id == id && c->major == 1 && c->ops &&
           c->ops_size >= size && c->limit >= limit;
}

typedef struct {
    uint8_t reg, mask, bits;
} field_t;
static int sequence(transaction_t t, const field_t *fields, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        int e = update(t, fields[i].reg, fields[i].mask, fields[i].bits);
        if (e) return e;
    }
    return 0;
}

// ES8311 Rev 8 pp.14-21,29. Slave, normal polarity, external 256fs.
// Master-only BCLK/LRCK dividers unused. Isolate ADCDAT on shared lines.
static int configure(transaction_t t)
{
    bool adc = t.d->cfg.mode == ES8311_BOTH;
    const field_t setup[] = {{1, 255, adc ? 0x3f : 0x35},
                             {2, 0xf8, 0},
                             {3, 0x7f, 16},
                             {4, 0x7f, 32},
                             {5, 255, 0},
                             {6, 0x20, 0},
                             {7, 0x30, adc ? 0 : 16},
                             // Philips 16-bit, left input. Mute both paths before starting CSM.
                             {9, 255, 12},
                             {10, 0x7f, 0x4c},
                             {0x31, 0x60, 0x60},
                             {0x32, 255, 0},
                             // Differential MIC1, 30 dB PGA as on the reference path, scale 0 dB.
                             {0x14, 0x7f, adc ? 0x1a : 0},
                             {0x16, 0x27, 0x20},
                             {0x17, 255, 0xbf},
                             {0x0e, 0x78, adc ? 0 : 0x60},
                             {0x12, 2, 0},
                             {0x13, 16, 16},
                             // Charge VMID, hold unused blocks in reset, then enter normal mode.
                             {0x0d, 255, adc ? 1 : 0x31},
                             {0, 255, adc ? 0x84 : 0x86}};
    int e = amplifier(t, false);
    if (!e) e = update(t, 0, 255, 31);
    if (!e) e = wait_ms(t, 5); // User Guide §9.1 suggests several milliseconds
    if (!e) e = sequence(t, setup, sizeof(setup) / sizeof(*setup));
    // Duplex capture carries ADCL + DACR (speaker reference) on one line.
    if (!e && adc) e = update(t, 0x44, 255, 0x58);
    if (!e) e = wait_ms(t, t.d->cfg.settle_ms);
    if (!e) e = update(t, 0x0d, 255, adc ? 2 : 0x32);
    return e;
}

static int initialize(es8311_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const es8311_config_t *c, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (!d || !query || !bus || !c || (c->address != 0x18 && c->address != 0x19) ||
        c->rate_hz != 16000 || c->external_mclk_hz != 4096000 || c->bits != 16 ||
        c->format != ES8311_PHILIPS || (c->mode != ES8311_DAC && c->mode != ES8311_BOTH) ||
        !c->settle_ms || c->settle_ms == UINT32_MAX ||
        (c->pa && (!c->pa_enable_ms || c->pa_enable_ms == UINT32_MAX)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->bus) return unlock(d, XIAOTAI_ERR_BUSY);
    const xiaotai_chip_cap_t *i = query(XIAOTAI_CHIP_I2C);
    if (!supports(i, XIAOTAI_CHIP_I2C, sizeof(*d->i2c), 2)) return unlock(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->i2c = i->ops;
    if (!d->i2c->transfer) return unlock(d, XIAOTAI_ERR_NOT_SUPPORTED);
    if (c->pa) {
        const xiaotai_chip_cap_t *g = query(XIAOTAI_CHIP_GPIO);
        if (!supports(g, XIAOTAI_CHIP_GPIO, sizeof(*d->gpio), 1))
            return unlock(d, XIAOTAI_ERR_NOT_SUPPORTED);
        d->gpio = g->ops;
        if (!d->gpio->write) return unlock(d, XIAOTAI_ERR_NOT_SUPPORTED);
    }
    if (ms != UINT32_MAX && (ms <= 5 || ms - 5 <= c->settle_ms)) return unlock(d, XIAOTAI_ERR_TIMEOUT);
    d->cfg = *c;
    d->bus = bus;
    uint8_t id;
    int e = transfer(t, 0xfd, 0, &id);
    if (!e && id != 0x83) e = XIAOTAI_ERR_NOT_FOUND;
    if (!e) e = transfer(t, 0xfe, 0, &id);
    if (!e && id != 0x11) e = XIAOTAI_ERR_NOT_FOUND;
    if (e) {
        d->bus = NULL;
        return unlock(d, e);
    }
    d->fault = d->playing = false;
    return finish(t, configure(t));
}

const es8311_driver_t es8311_driver = {"ES8311", initialize};

int es8311_dac_mute(es8311_t *d, bool mute, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    int e = enter(d, false);
    if (e) return e;
    if (d->playing == !mute) return unlock(d, 0);
    if (!mute && d->cfg.pa) {
        if (left(t) <= d->cfg.pa_enable_ms) return unlock(d, XIAOTAI_ERR_TIMEOUT);
        e = amplifier(t, true);
        if (!e) e = wait_ms(t, d->cfg.pa_enable_ms);
    }
    if (!e) e = update(t, 0x31, 0x60, mute ? 0x60 : 0);
    if (!e && mute) e = amplifier(t, false);
    if (!e) d->playing = !mute;
    return finish(t, e);
}

int es8311_volume(es8311_t *d, int half_db, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (half_db < -191 || half_db > 64) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d, false);
    return e ? e : finish(t, update(t, 0x32, 255, 191 + half_db));
}

int es8311_gain(es8311_t *d, int db, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (db < 0 || db > 42 || db % 6) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d, true);
    return e ? e : finish(t, update(t, 0x16, 7, db / 6));
}

int es8311_adc_mute(es8311_t *d, bool mute, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    int e = enter(d, true);
    return e ? e : finish(t, update(t, 0x0a, 0x40, mute ? 0x40 : 0));
}

int es8311_close(es8311_t *d, uint32_t ms)
{
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->bus) return unlock(d, 0);
    static const field_t down[] = {{0x0a, 0x40, 0x40}, {0x0e, 0x68, 0x68}, {0x12, 2, 2},
                                   {0x0d, 255, 0xfc},  {0, 255, 31},       {1, 255, 0}};
    int e = update(t, 0x31, 0x60, 0x60);
    if (!e) e = amplifier(t, false);
    if (!e) e = sequence(t, down, sizeof(down) / sizeof(*down));
    if (!e) d->bus = NULL;
    return finish(t, e);
}
