// SPDX-License-Identifier: MIT
#include "rx8025t.h"

// Epson RX-8025T ETM25E-01, sections 8.2 and 8.6.
enum {
    ADDRESS = 0x32, EXT = 0x0d, FLAG = 0x0e, CTRL = 0x0f,
    CSEL_DEFAULT = 0x40, RESET = 1, FAULTS = RX8025T_VLF | RX8025T_VDET,
    EVENT_FLAGS = 0x38, CALENDAR_BYTES = 7
};

static int finish(rx8025t_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}

static int begin(rx8025t_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    return d->bus ? 0 : finish(d, XIAOTAI_ERR_INVALID_STATE);
}

static int send_bytes(rx8025t_t *d, const uint8_t *tx, uint32_t n, uint32_t ms)
{
    return d->ops->transfer(d->bus, ADDRESS, tx, n, NULL, 0, ms);
}

static int read_flags(rx8025t_t *d, uint8_t *flags, uint32_t ms)
{
    uint8_t reg = FLAG, value;
    int e = d->ops->transfer(d->bus, ADDRESS, &reg, 1, &value, 1, ms);
    if (!e) *flags = value & FAULTS;
    return e;
}

static int configure(rx8025t_t *d, uint8_t flags, uint32_t ms)
{
    if (flags & RX8025T_VLF) {
        // Reset the divider and initialize RAM, disabled alarms and timer.
        // Leave the calendar untrusted until the caller supplies a valid time.
        const uint8_t reset[] = {CTRL, CSEL_DEFAULT | RESET};
        const uint8_t unused[] = {7, 0, 0x80, 0x80, 0x80, 0, 0};
        int e = send_bytes(d, reset, sizeof(reset), ms);
        if (e) return e;
        e = send_bytes(d, unused, sizeof(unused), ms);
        if (e) return e;
    }
    // Disable timer and interrupts, keep voltage history (write-zero-clear),
    // resume counting with the default compensation interval.
    const uint8_t setup[] = {EXT, 0, FAULTS | EVENT_FLAGS, CSEL_DEFAULT};
    return send_bytes(d, setup, sizeof(setup), ms);
}

static int initialize(rx8025t_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      uint32_t ms)
{
    if (!d || !query || !bus) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->bus) return finish(d, XIAOTAI_ERR_BUSY);
    const xiaotai_chip_cap_t *c = query(XIAOTAI_CHIP_I2C);
    if (!c || c->struct_size < sizeof(*c) || c->id != XIAOTAI_CHIP_I2C ||
        c->major != XIAOTAI_I2C_API_VERSION_MAJOR || c->limit < 1 + CALENDAR_BYTES ||
        c->ops_size < sizeof(*d->ops) || !c->ops) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_i2c_ops_t *ops = c->ops;
    if (!ops->transfer) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->ops = ops;
    d->bus = bus;
    uint8_t flags;
    int e = read_flags(d, &flags, ms);
    if (!e) e = configure(d, flags, ms);
    if (e) {
        d->bus = NULL;
        d->ops = NULL;
    }
    return finish(d, e);
}

const rx8025t_driver_t rx8025t_driver = {"RX8025T", initialize};

int rx8025t_flags(rx8025t_t *d, uint8_t *flags, uint32_t ms)
{
    if (!flags) return XIAOTAI_ERR_INVALID_ARG;
    int e = begin(d);
    if (e) return e;
    return finish(d, read_flags(d, flags, ms));
}

static bool valid(const rx8025t_time_t *t)
{
    static const uint8_t days[] = {31,28,31,30,31,30,31,31,30,31,30,31};
    if (t->year < 2000 || t->year > 2099 || !t->month || t->month > 12 ||
        t->weekday > 6 || t->hour > 23 || t->minute > 59 || t->second > 59) return false;
    unsigned max = days[t->month - 1];
    if (t->month == 2 && t->year % 4 == 0) ++max;
    return t->day && t->day <= max;
}

static unsigned decode(uint8_t b)
{
    return (b >> 4) * 10 + (b & 15);
}

int rx8025t_read(rx8025t_t *d, rx8025t_time_t *out, uint32_t ms)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    int e = begin(d);
    if (e) return e;
    uint8_t reg = 0, b[CALENDAR_BYTES], flags;
    e = d->ops->transfer(d->bus, ADDRESS, &reg, 1, b, sizeof(b), ms);
    if (!e) e = read_flags(d, &flags, ms);
    if (e) return finish(d, e);
    if (flags & RX8025T_VLF) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    for (size_t i = 0; i < sizeof(b); ++i) {
        if (i != 3 && ((b[i] & 15) > 9 || (b[i] >> 4) > 9))
            return finish(d, XIAOTAI_ERR_INVALID_RESPONSE);
    }
    // WEEK is one-hot, unlike the six BCD counters.
    unsigned week = 0;
    while (week < 7 && b[3] != (1u << week)) ++week;
    rx8025t_time_t t = {2000 + decode(b[6]), decode(b[5]), decode(b[4]), week,
                         decode(b[2]), decode(b[1]), decode(b[0])};
    if (!valid(&t)) return finish(d, XIAOTAI_ERR_INVALID_RESPONSE);
    *out = t;
    return finish(d, 0);
}

static uint8_t encode(unsigned v)
{
    return (v / 10) * 16 + v % 10;
}

int rx8025t_write(rx8025t_t *d, const rx8025t_time_t *t, uint32_t ms)
{
    if (!t || !valid(t)) return XIAOTAI_ERR_INVALID_ARG;
    int e = begin(d);
    if (e) return e;
    uint8_t flags;
    e = read_flags(d, &flags, ms);
    if (!e && (flags & RX8025T_VLF)) e = configure(d, flags, ms);
    if (e) return finish(d, e);
    const uint8_t tx[] = {0, encode(t->second), encode(t->minute), encode(t->hour),
                          1u << t->weekday, encode(t->day), encode(t->month),
                          encode(t->year - 2000)};
    e = send_bytes(d, tx, sizeof(tx), ms);
    if (!e && flags) {
        const uint8_t ack[] = {FLAG, EVENT_FLAGS | (FAULTS & ~flags)};
        e = send_bytes(d, ack, sizeof(ack), ms);
    }
    return finish(d, e);
}

int rx8025t_close(rx8025t_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    d->bus = NULL;
    d->ops = NULL;
    return finish(d, 0);
}
