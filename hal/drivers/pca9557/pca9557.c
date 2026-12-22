// SPDX-License-Identifier: MIT
#include "pca9557.h"
#include "xiaotai/port/os.h"

typedef struct {
    int64_t start;
    uint32_t ms;
} budget_t;

static budget_t begin(uint32_t ms)
{
    return (budget_t){xiaotai_time_us(), ms};
}

static uint32_t left(budget_t b)
{
    if (!b.ms || b.ms == UINT32_MAX) return b.ms;
    uint64_t elapsed = (xiaotai_time_us() - b.start) / 1000;
    return elapsed >= b.ms ? 0 : b.ms - elapsed;
}

static int finish(pca9557_t *d, int err)
{
    atomic_store(&d->busy, false);
    return err;
}

static int enter(pca9557_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    return d->bus ? 0 : finish(d, XIAOTAI_ERR_INVALID_STATE);
}

// SCPS133K §7.4. One combined read or one register write per transaction.
// No persistent shadow: even a failed transfer may have changed the latch.
static int transfer(pca9557_t *d, budget_t b, uint8_t reg, uint8_t value, uint8_t *rx)
{
    uint32_t ms = left(b);
    if (b.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
    uint8_t tx[] = {reg, value};
    int e = d->i2c->transfer(d->bus, d->address, tx, rx ? 1 : 2, rx, rx ? 1 : 0, ms);
    return b.ms && !left(b) ? XIAOTAI_ERR_TIMEOUT : e;
}

static int update(pca9557_t *d, budget_t b, uint8_t reg, uint32_t mask, uint32_t bits)
{
    uint8_t old = 0;
    if (mask != 255) {
        int e = transfer(d, b, reg, 0, &old);
        if (e) return e;
    }
    return transfer(d, b, reg, (old & ~mask) | bits, NULL);
}

int pca9557_read(pca9557_t *d, enum pca9557_register reg, uint32_t mask, uint32_t *bits, uint32_t ms)
{
    budget_t b = begin(ms);
    if (!bits || (unsigned)reg > PCA_INPUTS || !mask || mask > 255) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    uint8_t value;
    e = transfer(d, b, reg, 0, &value);
    if (!e) *bits = value & mask;
    return finish(d, e);
}

int pca9557_invert(pca9557_t *d, uint32_t mask, uint32_t bits, uint32_t ms)
{
    budget_t b = begin(ms);
    if (!mask || mask > 255 || (bits & ~mask)) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    return finish(d, update(d, b, PCA_INVERT, mask, bits));
}

int pca9557_write(pca9557_t *d, uint32_t mask, uint32_t levels, uint32_t ms)
{
    budget_t b = begin(ms);
    if (!mask || mask > 255 || (levels & ~mask)) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    uint8_t inputs;
    e = transfer(d, b, PCA_INPUTS, 0, &inputs);
    if (!e && (inputs & mask)) e = XIAOTAI_ERR_INVALID_STATE;
    if (!e) e = update(d, b, PCA_LATCH, mask, levels);
    return finish(d, e);
}

int pca9557_direction(pca9557_t *d, uint32_t mask, uint32_t outputs, uint32_t levels, uint32_t ms)
{
    budget_t b = begin(ms);
    if (!mask || mask > 255 || (outputs & ~mask) || (levels & ~outputs)) return XIAOTAI_ERR_INVALID_ARG;
    int e = enter(d);
    if (e) return e;
    if (outputs) e = update(d, b, PCA_LATCH, outputs, levels);
    if (!e) e = update(d, b, PCA_INPUTS, mask, mask ^ outputs);
    return finish(d, e);
}

static int configure(void *ctx, uint32_t pin, uint32_t dir, uint32_t level, uint32_t ms)
{
    if (pin >= 8 || dir > 1 || level > dir) return XIAOTAI_ERR_INVALID_ARG;
    return pca9557_direction(ctx, 1U << pin, dir << pin, level << pin, ms);
}

static int read_pin(void *ctx, uint32_t pin, uint32_t *level, uint32_t ms)
{
    if (pin >= 8 || !level) return XIAOTAI_ERR_INVALID_ARG;
    uint32_t bits;
    int e = pca9557_read(ctx, PCA_PINS, 1U << pin, &bits, ms);
    if (!e) *level = bits >> pin;
    return e;
}

static int write_pin(void *ctx, uint32_t pin, uint32_t level, uint32_t ms)
{
    if (pin >= 8 || level > 1) return XIAOTAI_ERR_INVALID_ARG;
    return pca9557_write(ctx, 1U << pin, level << pin, ms);
}

static bool supports(const xiaotai_chip_cap_t *c, uint32_t id, uint32_t size, uint32_t limit)
{
    return c && c->struct_size >= sizeof(*c) && c->id == id && c->major == 1 &&
           c->ops_size >= size && c->ops && c->limit >= limit;
}

static int initialize(pca9557_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const pca9557_config_t *cfg, uint32_t ms)
{
    budget_t b = begin(ms);
    if (!d || !query || !bus || !cfg || cfg->address < 0x18 || cfg->address > 0x1f ||
        cfg->outputs > 255 || cfg->levels > 255 || cfg->invert > 255) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->bus) return finish(d, XIAOTAI_ERR_BUSY);
    const xiaotai_chip_cap_t *i = query(XIAOTAI_CHIP_I2C);
    if (!supports(i, XIAOTAI_CHIP_I2C, sizeof(*d->i2c), 2))
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->i2c = i->ops;
    if (!d->i2c->transfer) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_chip_cap_t *g = query(XIAOTAI_CHIP_GPIO);
    d->gpio = supports(g, XIAOTAI_CHIP_GPIO, sizeof(*d->gpio), 8) &&
              (g->features & XIAOTAI_GPIO_VIRTUAL) ? g->ops : NULL;
    d->provider = (xiaotai_gpio_provider_t){sizeof(d->provider), d, configure, read_pin, write_pin};
    d->address = cfg->address;
    d->bus = bus;
    // Also safe on warm restart: tri-state before replacing the entire latch.
    int e = transfer(d, b, PCA_INPUTS, 255, NULL);
    if (!e) e = transfer(d, b, PCA_LATCH, cfg->levels, NULL);
    if (!e) e = transfer(d, b, PCA_INVERT, cfg->invert, NULL);
    if (!e && cfg->outputs) e = transfer(d, b, PCA_INPUTS, 255 ^ cfg->outputs, NULL);
    if (e) d->bus = NULL;
    return finish(d, e);
}

const pca9557_driver_t pca9557_driver = {"PCA9557", initialize};

int pca9557_bind(pca9557_t *d, uint32_t first)
{
    int e = enter(d);
    if (e) return e;
    if (d->binding) return finish(d, XIAOTAI_ERR_BUSY);
    if (!d->gpio || !d->gpio->bind || !d->gpio->unbind) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_gpio_binding_t *v;
    e = d->gpio->bind(first, 8, &d->provider, &v);
    if (!e) d->binding = v;
    return finish(d, e);
}

int pca9557_unbind(pca9557_t *d, uint32_t ms)
{
    budget_t b = begin(ms);
    int e = enter(d);
    if (e) return e;
    if (!d->binding) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    // #195 close never enters the provider. Racing callbacks fail fast with
    // BUSY, so draining references cannot wait on this guard.
    e = d->gpio->unbind(d->binding, left(b));
    if (!e) d->binding = NULL;
    return finish(d, e);
}

int pca9557_close(pca9557_t *d)
{
    int e = enter(d);
    if (e) return e;
    if (d->binding) return finish(d, XIAOTAI_ERR_BUSY);
    d->bus = NULL;
    return finish(d, 0);
}
