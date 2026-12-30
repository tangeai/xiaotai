// SPDX-License-Identifier: MIT
#include <stddef.h>
#include "tca9554.h"

static int finish(tca9554_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}

static int transfer(tca9554_t *d, uint8_t reg, uint8_t value, uint8_t *rx, uint32_t ms)
{
    uint8_t tx[] = {reg, value};
    return d->ops->transfer(d->bus, d->address, tx, rx ? 1 : 2, rx, rx ? 1 : 0, ms);
}

// TI TCA9554 / TCA9554A: snapshot all writable registers, not reset defaults.
// Preload the latch before enabling outputs; never sample INPUT during open.
static int configure(tca9554_t *d, const tca9554_config_t *cfg, uint32_t ms)
{
    const uint8_t regs[] = {TCA9554_OUTPUT, TCA9554_POLARITY, TCA9554_CONFIG};
    uint8_t old[sizeof(regs)];
    for (size_t i = 0; i < sizeof(regs); ++i) {
        int e = transfer(d, regs[i], 0, &old[i], ms);
        if (e) return e;
    }
    // Keep only common outputs enabled while changing either latch image.
    const uint8_t safe_cfg = (uint8_t)(old[2] | cfg->inputs);
    int e;
    if (safe_cfg != old[2]) {
        e = transfer(d, TCA9554_CONFIG, safe_cfg, NULL, ms);
        if (e) goto restore_config;
    }
    e = transfer(d, TCA9554_OUTPUT, cfg->levels, NULL, ms);
    bool attempted_polarity = !e;
    if (!e) e = transfer(d, TCA9554_POLARITY, cfg->polarity, NULL, ms);
    if (!e) {
        e = transfer(d, TCA9554_CONFIG, cfg->inputs, NULL, ms);
        if (!e) return 0;
        // A timeout may follow a completed write. Disable new outputs first.
        if (transfer(d, TCA9554_CONFIG, safe_cfg, NULL, ms)) return e;
    }
    int latch_error = transfer(d, TCA9554_OUTPUT, old[0], NULL, ms);
    if (attempted_polarity)
        (void)transfer(d, TCA9554_POLARITY, old[1], NULL, ms);
    if (latch_error) return e; // Do not enable outputs with an uncertain latch.
restore_config:
    if (safe_cfg != old[2])
        (void)transfer(d, TCA9554_CONFIG, old[2], NULL, ms);
    return e;
}

static int initialize(tca9554_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const tca9554_config_t *cfg, uint32_t ms)
{
    if (!d || !query || !bus || !cfg) return XIAOTAI_ERR_INVALID_ARG;
    uint32_t addr = cfg->address;
    if (!(addr >= 0x20 && addr <= 0x27) && !(addr >= 0x38 && addr <= 0x3f))
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->bus) return finish(d, XIAOTAI_ERR_BUSY);
    const xiaotai_chip_cap_t *c = query(XIAOTAI_CHIP_I2C);
    if (!c || c->struct_size < sizeof(*c) || c->id != XIAOTAI_CHIP_I2C ||
        c->major != XIAOTAI_I2C_API_VERSION_MAJOR || c->limit < 2 ||
        c->ops_size < sizeof(*d->ops) || !c->ops) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_i2c_ops_t *ops = c->ops;
    if (!ops->transfer) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->ops = ops;
    d->address = addr;
    d->bus = bus;
    int e = configure(d, cfg, ms);
    if (e) {
        d->bus = NULL;
        d->ops = NULL;
    } else {
        d->output = cfg->levels;
        d->output_valid = true;
    }
    return finish(d, e);
}

const tca9554_driver_t tca9554_driver = {"TCA9554", initialize};

int tca9554_read(tca9554_t *d, tca9554_reg_t reg, uint8_t *value, uint32_t ms)
{
    if (!d || !value || (unsigned)reg > TCA9554_CONFIG) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->bus) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    uint8_t sample;
    int e = transfer(d, reg, 0, &sample, ms);
    if (!e) {
        *value = sample;
        if (reg == TCA9554_OUTPUT) {
            d->output = sample;
            d->output_valid = true;
        }
    }
    return finish(d, e);
}

static int write_reg(tca9554_t *d, tca9554_reg_t reg, uint8_t value, uint32_t ms)
{
    int e = transfer(d, reg, value, NULL, ms);
    if (reg == TCA9554_OUTPUT) {
        d->output_valid = !e;
        if (!e) d->output = value;
    }
    return e;
}

int tca9554_write(tca9554_t *d, tca9554_reg_t reg, uint8_t value, uint32_t ms)
{
    if (!d || reg < TCA9554_OUTPUT || reg > TCA9554_CONFIG) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->bus) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    return finish(d, write_reg(d, reg, value, ms));
}

int tca9554_write_pin(tca9554_t *d, uint32_t pin, bool high, uint32_t ms)
{
    if (!d || pin > 7) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->bus) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    uint8_t old = d->output;
    if (!d->output_valid) {
        int e = transfer(d, TCA9554_OUTPUT, 0, &old, ms);
        if (e) return finish(d, e);
    }
    uint8_t mask = 1u << pin;
    uint8_t next = high ? old | mask : old & ~mask;
    return finish(d, write_reg(d, TCA9554_OUTPUT, next, ms));
}

int tca9554_close(tca9554_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    d->bus = NULL;
    d->ops = NULL;
    d->output_valid = false;
    return finish(d, 0);
}
