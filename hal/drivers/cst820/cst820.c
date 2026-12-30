// SPDX-License-Identifier: MIT
#include "cst820.h"
#include <stddef.h>

enum {
    ADDRESS = 0x15,
    REPORT = 0x02,
    REPORT_BYTES = 5,
    POWER_MODE = 0xa5,
    CHIP_ID = 0xa7,
    DISABLE_AUTO_SLEEP = 0xfe
};

static int fetch(cst820_t *d, uint8_t reg, uint8_t *data, uint32_t len, uint32_t ms)
{
    return d->i2c->transfer(d->bus, ADDRESS, &reg, 1, data, len, ms);
}

static int write_reg(cst820_t *d, uint8_t reg, uint8_t value, uint32_t ms)
{
    const uint8_t tx[] = {reg, value};
    return d->i2c->transfer(d->bus, ADDRESS, tx, sizeof tx, NULL, 0, ms);
}

static int activate(cst820_t *d, uint32_t ms)
{
    uint8_t id;
    int e = d->cfg.reset ? d->cfg.reset(d->cfg.ctx, ms) : 0;
    if (e)
        return e;
    e = fetch(d, CHIP_ID, &id, 1, ms);
    if (e)
        return e;
    if (id != 0xb7 && id != 0xb4 && id != 0xb5 && id != 0xb6)
        return XIAOTAI_ERR_INVALID_RESPONSE;

    e = write_reg(d, DISABLE_AUTO_SLEEP, !d->cfg.auto_sleep, ms);
    if (!e)
        d->state = CST820_ACTIVE;
    return e;
}

static int open_touch(cst820_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const cst820_config_t *cfg, uint32_t ms)
{
    if (!d || !query || !bus || !cfg || cfg->address != ADDRESS ||
        !cfg->width || cfg->width > 4096 || !cfg->height || cfg->height > 4096)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != CST820_CLOSED)
        return XIAOTAI_ERR_INVALID_STATE;

    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof *cap || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != 1 || !cap->ops || cap->ops_size < sizeof *d->i2c ||
        cap->limit < 1 + REPORT_BYTES)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->open || !ops->transfer || !ops->close)
        return XIAOTAI_ERR_NOT_SUPPORTED;

    cst820_t candidate = {.cfg = *cfg, .bus = bus, .i2c = ops};
    int e = activate(&candidate, ms);
    if (!e)
        *d = candidate;
    return e;
}
const cst820_driver_t cst820_driver = {"CST820", open_touch};

int cst820_read(cst820_t *d, cst820_point_t *out, uint32_t ms)
{
    if (!d || !out)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != CST820_ACTIVE)
        return XIAOTAI_ERR_INVALID_STATE;

    uint8_t raw[REPORT_BYTES];
    int e = fetch(d, REPORT, raw, sizeof raw, ms);
    if (e) {
        d->state = CST820_RECOVERY;
        return e;
    }

    // An empty report releases the contact. The coordinate bytes are stale.
    unsigned count = raw[0] & 0x0f;
    if (!count) {
        *out = (cst820_point_t){.event = CST820_UP};
        return 0;
    }
    unsigned event = raw[1] >> 6;
    uint32_t x = ((uint32_t)(raw[1] & 0x0f) << 8) | raw[2];
    uint32_t y = ((uint32_t)(raw[3] & 0x0f) << 8) | raw[4];
    if (count != 1 || event > CST820_CONTACT || x >= d->cfg.width || y >= d->cfg.height)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    *out = (cst820_point_t){(enum cst820_event)event, x, y};
    return 0;
}

bool cst820_needs_recovery(const cst820_t *d)
{
    return d && d->state == CST820_RECOVERY;
}

int cst820_sleep(cst820_t *d, uint32_t ms)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != CST820_ACTIVE)
        return XIAOTAI_ERR_INVALID_STATE;
    // Even a failed transfer may have put the chip to sleep.
    int e = write_reg(d, POWER_MODE, 3, ms);
    d->state = e ? CST820_RECOVERY : CST820_SLEEP;
    return e;
}

int cst820_wake(cst820_t *d, uint32_t ms)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != CST820_SLEEP && d->state != CST820_RECOVERY)
        return XIAOTAI_ERR_INVALID_STATE;
    d->state = CST820_RECOVERY;
    return activate(d, ms);
}

int cst820_close(cst820_t *d)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    *d = (cst820_t){0};
    return 0;
}
