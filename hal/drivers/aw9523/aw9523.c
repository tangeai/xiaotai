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
    const uint8_t dir[] = {(uint8_t)~cfg->outputs, (uint8_t)(~cfg->outputs >> 8)};
    const uint8_t ctrl = (uint8_t)((old[2] & ~0x10u) | (cfg->push_pull_p0 ? PUSH_PULL : 0));
    const bool release_p0 = (old[2] & PUSH_PULL) && !cfg->push_pull_p0;
    // Record each intermediate direction: reversing the same steps releases
    // new outputs before restoring latches, then enables the old outputs last.
    struct step { uint8_t reg, value, restore; } steps[9];
    size_t n = 0;
    for (unsigned b = 0; b < 2; ++b) {
        uint8_t safe = (uint8_t)(old[3 + b] | dir[b]);
        if (safe != old[3 + b])
            steps[n++] = (struct step){(uint8_t)(DIR + b), safe, old[3 + b]};
        old[3 + b] = safe;
    }
    struct step control = {CTRL, ctrl, old[2]};
    if (release_p0) steps[n++] = control;
    steps[n++] = (struct step){OUT, (uint8_t)cfg->levels, old[0]};
    steps[n++] = (struct step){OUT + 1, (uint8_t)(cfg->levels >> 8), old[1]};
    if (!release_p0) steps[n++] = control;
    steps[n++] = (struct step){DIR, dir[0], old[3]};
    steps[n++] = (struct step){DIR + 1, dir[1], old[4]};
    steps[n++] = (struct step){MODE, 0xff, old[5]};
    steps[n++] = (struct step){MODE + 1, 0xff, old[6]};
    for (size_t i = 0; i < n; ++i) {
        e = transfer(d, steps[i].reg, steps[i].value, NULL, ms);
        if (e) {
            // A failed write may have latched. Stop on a second fault:
            // later steps depend on the preceding restore being confirmed.
            for (size_t j = i + 1; j > 0; --j)
                if (transfer(d, steps[j - 1].reg, steps[j - 1].restore, NULL, ms)) break;
            return e;
        }
    }
    return 0;
}

static int initialize(aw9523_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const aw9523_config_t *cfg, uint32_t ms)
{
    if (!d || !query || !bus || !cfg || cfg->address < 0x58 || cfg->address > 0x5b ||
        cfg->outputs > UINT16_MAX || (cfg->levels & ~cfg->outputs)) return XIAOTAI_ERR_INVALID_ARG;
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
    int e = transfer(d, (uint8_t)bank, 0, &value, ms);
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
    uint8_t reg = (uint8_t)(OUT + bank);
    int e = mask == UINT8_MAX ? 0 : transfer(d, reg, 0, &old, ms);
    if (!e) e = transfer(d, reg, (uint8_t)((old & ~mask) | levels), NULL, ms);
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
