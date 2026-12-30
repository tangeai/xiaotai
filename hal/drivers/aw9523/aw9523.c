// SPDX-License-Identifier: MIT
#include "aw9523.h"

// AW9523B V2.4 table 4. Preload latches before changing direction.
enum { OUT = 2, DIR = 4, ID = 0x10, CTRL = 0x11, MODE = 0x12, PUSH_PULL = 0x10 };

static int finish(aw9523_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}

static int transfer(aw9523_t *d, uint8_t reg, uint8_t value, uint8_t *rx, uint32_t ms)
{
    uint8_t tx[] = {reg, value};
    return d->ops->transfer(d->bus, d->address, tx, rx ? 1 : 2, rx, rx ? 1 : 0, ms);
}

static int configure(aw9523_t *d, const aw9523_config_t *cfg, uint32_t ms)
{
    uint8_t id;
    int e = transfer(d, ID, 0, &id, ms);
    if (e) return e;
    if (id != 0x23) return XIAOTAI_ERR_INVALID_RESPONSE;

    const uint8_t regs[] = {OUT, OUT + 1, CTRL, DIR, DIR + 1, MODE, MODE + 1};
    uint8_t old[sizeof(regs)];
    for (size_t i = 0; i < sizeof(regs); ++i) {
        e = transfer(d, regs[i], 0, &old[i], ms);
        if (e) return e;
    }
    const uint8_t values[] = {
        cfg->levels, cfg->levels >> 8,
        (old[2] & ~PUSH_PULL) | (cfg->push_pull_p0 ? PUSH_PULL : 0),
        ~cfg->outputs, ~cfg->outputs >> 8, 0xff, 0xff
    };
    for (size_t i = 0; i < sizeof(regs); ++i) {
        e = transfer(d, regs[i], values[i], NULL, ms);
        if (e) {
            // Even the failed transaction may have reached the latch.
            // Keep the first error and try every restore despite later NACKs.
            for (size_t j = i + 1; j > 0; --j)
                (void)transfer(d, regs[j - 1], old[j - 1], NULL, ms);
            return e;
        }
    }
    return 0;
}

static int initialize(aw9523_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const aw9523_config_t *cfg, uint32_t ms)
{
    if (!d || !query || !bus || !cfg || cfg->address < 0x58 || cfg->address > 0x5b ||
        cfg->levels > UINT16_MAX || cfg->outputs > UINT16_MAX) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->bus) return finish(d, XIAOTAI_ERR_BUSY);
    const xiaotai_chip_cap_t *c = query(XIAOTAI_CHIP_I2C);
    if (!c || c->struct_size < sizeof(*c) || c->id != XIAOTAI_CHIP_I2C ||
        c->major != XIAOTAI_I2C_API_VERSION_MAJOR || c->limit < 2 ||
        c->ops_size < sizeof(*d->ops) || !c->ops) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_i2c_ops_t *ops = c->ops;
    if (!ops->transfer) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->ops = ops;
    d->address = cfg->address;
    d->bus = bus;
    int e = configure(d, cfg, ms);
    if (e) {
        d->bus = NULL;
        d->ops = NULL;
    }
    return finish(d, e);
}

const aw9523_driver_t aw9523_driver = {"AW9523", initialize};

int aw9523_read(aw9523_t *d, uint32_t bank, uint8_t *pins, uint32_t ms)
{
    if (!d || bank > 1 || !pins) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->bus) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    uint8_t value;
    int e = transfer(d, bank, 0, &value, ms);
    if (!e) *pins = value;
    return finish(d, e);
}

int aw9523_write(aw9523_t *d, uint32_t bank, uint32_t mask, uint32_t levels, uint32_t ms)
{
    if (!d || bank > 1 || !mask || mask > UINT8_MAX || (levels & ~mask))
        return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (!d->bus) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    // A previous failed write may have latched. Never merge with a cached byte.
    uint8_t old = 0;
    int e = mask == UINT8_MAX ? 0 : transfer(d, OUT + bank, 0, &old, ms);
    if (!e) e = transfer(d, OUT + bank, (old & ~mask) | levels, NULL, ms);
    return finish(d, e);
}

int aw9523_close(aw9523_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    d->bus = NULL;
    d->ops = NULL;
    return finish(d, 0);
}
