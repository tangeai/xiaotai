// SPDX-License-Identifier: MIT
#include "xl9555.h"

static int finish(xl9555_t *d, int error)
{
    atomic_store(&d->busy, false);
    return error;
}

static int enter(xl9555_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    return d->state == XL9555_ACTIVE ? 0 : finish(d, XIAOTAI_ERR_INVALID_STATE);
}

/* XL9535/XL9555 and PCA9555 command tables: even register = port 0.
 * Address each byte explicitly; no auto-increment or host endian assumption. */
static int transfer(xl9555_t *d, uint8_t reg, uint8_t value, uint8_t *rx)
{
    uint8_t tx[] = {reg, value};
    int e = d->i2c->transfer(d->bus, d->address, tx, rx ? 1 : 2,
                             rx, rx ? 1 : 0, 100);
    if (e) d->state = XL9555_CLOSE_ONLY;
    return e;
}

static int program(xl9555_t *d, enum xl9555_register pair, uint32_t mask, uint32_t value)
{
    int e = 0;
    if (mask & 0xff) e = transfer(d, 2 * pair, value, NULL);
    if (!e && (mask & 0xff00)) e = transfer(d, 2 * pair + 1, value >> 8, NULL);
    return e;
}

static bool valid_config(const xl9555_config_t *cfg)
{
    return cfg && cfg->address >= 0x20 && cfg->address <= 0x27 &&
           (cfg->outputs | cfg->levels | cfg->invert) <= UINT16_MAX &&
           !(cfg->levels & ~cfg->outputs);
}

static int apply(xl9555_t *d, uint32_t safe_cfg, struct xl9555_shadow target)
{
    int e = program(d, XL9555_CONFIG, UINT16_MAX, safe_cfg);
    if (!e) e = program(d, XL9555_LATCH, UINT16_MAX, target.levels);
    if (!e) e = program(d, XL9555_POLARITY, UINT16_MAX, target.invert);
    if (!e) e = program(d, XL9555_CONFIG, UINT16_MAX, ~target.outputs);
    return e;
}

static int start(xl9555_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                 const xl9555_config_t *cfg)
{
    if (!d || !query || !bus || !valid_config(cfg)) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->state != XL9555_CLOSED) return finish(d, XIAOTAI_ERR_BUSY);
    const xiaotai_chip_cap_t *c = query(XIAOTAI_CHIP_I2C);
    if (!c || c->struct_size < sizeof(*c) || c->id != XIAOTAI_CHIP_I2C ||
        c->major != XIAOTAI_I2C_API_VERSION_MAJOR || c->limit < 2 ||
        c->ops_size < sizeof(xiaotai_i2c_ops_t) || !c->ops)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_i2c_ops_t *ops = c->ops;
    if (!ops->transfer)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);

    d->bus = bus;
    d->i2c = ops;
    d->address = cfg->address; /* Needed for close even on partial setup. */
    struct xl9555_shadow initial = {cfg->outputs, cfg->levels, cfg->invert};
    int e = apply(d, UINT16_MAX, initial);
    if (!e) {
        d->committed = initial;
        d->state = XL9555_ACTIVE;
    }
    return finish(d, e);
}

const xl9555_driver_t xl9555_driver = {"XL9555", start};
const xl9555_driver_t pca9555_driver = {"PCA9555", start};

int xl9555_read(xl9555_t *d, enum xl9555_register pair, uint32_t *bits)
{
    if (!bits || (unsigned)pair > XL9555_CONFIG) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    uint8_t lo, hi;
    e = transfer(d, 2 * pair, 0, &lo);
    if (!e) e = transfer(d, 2 * pair + 1, 0, &hi);
    if (!e) *bits = lo | ((uint32_t)hi << 8);
    return finish(d, e);
}

static bool valid(uint32_t mask, uint32_t bits)
{
    return mask && mask <= UINT16_MAX && !(bits & ~mask);
}

int xl9555_write(xl9555_t *d, uint32_t mask, uint32_t levels)
{
    if (!valid(mask, levels)) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    if (mask & ~d->committed.outputs) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    levels |= d->committed.levels & ~mask;
    e = program(d, XL9555_LATCH, mask, levels);
    if (!e) d->committed.levels = levels;
    return finish(d, e);
}

int xl9555_write_pin(xl9555_t *d, uint32_t pin, uint32_t level)
{
    if (pin >= 16 || level > 1) return XIAOTAI_ERR_INVALID_ARG;
    return xl9555_write(d, 1U << pin, level << pin);
}

int xl9555_invert(xl9555_t *d, uint32_t mask, uint32_t invert)
{
    if (!valid(mask, invert)) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    invert |= d->committed.invert & ~mask;
    e = program(d, XL9555_POLARITY, mask, invert);
    if (!e) d->committed.invert = invert;
    return finish(d, e);
}

static int transition(xl9555_t *d, struct xl9555_shadow next)
{
    /* Only outputs shared by both states may drive during either sequence.
     * On a partial write we cannot know which configuration reached the chip. */
    uint32_t safe_cfg = UINT16_MAX & ~(d->committed.outputs & next.outputs);
    int e = apply(d, safe_cfg, next);
    if (e) (void)apply(d, safe_cfg, d->committed);
    else d->committed = next;
    return e;
}

int xl9555_configure(xl9555_t *d, const xl9555_config_t *cfg)
{
    if (!valid_config(cfg)) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    if (cfg->address != d->address) return finish(d, XIAOTAI_ERR_INVALID_ARG);
    struct xl9555_shadow next = {cfg->outputs, cfg->levels, cfg->invert};
    return finish(d, transition(d, next));
}

int xl9555_direction(xl9555_t *d, uint32_t mask, uint32_t outputs, uint32_t levels)
{
    if (!valid(mask, outputs) || (levels & ~outputs)) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    struct xl9555_shadow next = d->committed;
    next.levels = (next.levels & ~outputs) | levels;
    next.outputs = (next.outputs & ~mask) | outputs;
    return finish(d, transition(d, next));
}

int xl9555_close(xl9555_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->state == XL9555_CLOSED) return finish(d, 0);
    int e = program(d, XL9555_CONFIG, UINT16_MAX, UINT16_MAX);
    if (!e) {
        d->state = XL9555_CLOSED;
        d->bus = NULL;
        d->i2c = NULL;
        d->address = 0;
        d->committed = (struct xl9555_shadow){0};
    }
    return finish(d, e);
}
