// SPDX-License-Identifier: MIT
#include "axp2101.h"
#include <stddef.h>

enum {
    ENABLE = 0x90,
    ICC = 0x62,
    COMMON = 0x10,
    INVALID = XIAOTAI_ERR_INVALID_ARG,
    STATE = XIAOTAI_ERR_INVALID_STATE,
    BAD = XIAOTAI_ERR_INVALID_RESPONSE
};

static const struct {
    uint8_t reg, bit;
    unsigned max_mv;
} outputs[AXP_RAILS] = {{0x92, 1, 3500},  {0x93, 2, 3500},  {0x94, 4, 3500},  {0x95, 8, 3500},
                        {0x96, 16, 3500}, {0x97, 32, 3500}, {0x99, 128, 3300}};

const axp2101_policy_t axp2101_cores3_lite = {.rails = {[AXP_ALDO1] = {1800, 1800, false},
                                                        [AXP_ALDO2] = {3300, 3300, false},
                                                        [AXP_ALDO4] = {3300, 3300, false}}};

static bool valid(const axp2101_policy_t *p)
{
    if (!p || p->max_charge_ma > 1000)
        return false;
    for (unsigned i = 0; i < AXP_RAILS; i++) {
        axp2101_limit_t l = p->rails[i];
        if (!l.min_mv && !l.max_mv && !l.may_disable)
            continue;
        if (l.min_mv < 500 || l.max_mv > outputs[i].max_mv || l.min_mv > l.max_mv || l.min_mv % 100 ||
            l.max_mv % 100)
            return false;
        if (i == AXP_DLDO1 && !p->dldo1_ldo_confirmed)
            return false;
    }
    return true;
}
static int lock(axp2101_t *d)
{
    if (!d)
        return INVALID;
    return atomic_exchange(&d->busy, true) ? XIAOTAI_ERR_BUSY : 0;
}
static int finish(axp2101_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}
static int read_reg(axp2101_t *d, uint8_t r, uint8_t *v, uint32_t ms)
{
    return d->ops->transfer(d->bus, 0x34, &r, 1, v, 1, ms);
}
static int write_reg(axp2101_t *d, uint8_t r, uint8_t v, uint32_t ms)
{
    uint8_t tx[] = {r, v};
    return d->ops->transfer(d->bus, 0x34, tx, 2, NULL, 0, ms);
}
// An ACK can be lost after a write. Fence further commands until the
// register is observed in one of the two known states, even across close.
static int recover(axp2101_t *d, uint32_t ms)
{
    if (!d->pending)
        return 0;
    uint8_t v;
    int e = read_reg(d, d->pending, &v, ms);
    if (e)
        return e;
    if (v != d->before && v != d->after)
        return BAD;
    d->pending = 0;
    return 0;
}
static int write_verified(axp2101_t *d, uint8_t r, uint8_t old, uint8_t next, uint32_t ms)
{
    d->pending = r;
    d->before = old;
    d->after = next;
    int e = write_reg(d, r, next, ms);
    uint8_t v;
    if (!e)
        e = read_reg(d, r, &v, ms);
    if (e)
        return e;
    if (v != next)
        return BAD;
    d->pending = 0;
    return 0;
}
static int change(axp2101_t *d, uint8_t r, uint8_t old, uint8_t next, uint32_t ms)
{
    return old == next ? 0 : write_verified(d, r, old, next, ms);
}
static int open_device(axp2101_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *b,
                       const axp2101_policy_t *p, uint32_t ms)
{
    if (!query || !b || !valid(p))
        return INVALID;
    int e = lock(d);
    if (e)
        return e;
    if (d->bus || d->shutdown)
        return finish(d, STATE);
    const xiaotai_chip_cap_t *c = query(XIAOTAI_CHIP_I2C);
    if (!c || c->struct_size < sizeof(*c) || c->id != XIAOTAI_CHIP_I2C || c->major != 1 ||
        c->limit < 2 || c->ops_size < sizeof(*d->ops) || !c->ops ||
        !((const xiaotai_i2c_ops_t *)c->ops)->transfer)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->ops = c->ops;
    d->bus = b;
    uint8_t id;
    e = read_reg(d, 3, &id, ms);
    // chip_id_h[7:6], chip_version[5:4], chip_id_l[3:0].
    if (!e && (id & 0xcf) != 0x4a)
        e = XIAOTAI_ERR_NOT_FOUND;
    if (!e)
        e = recover(d, ms);
    if (e) {
        d->bus = NULL;
        d->ops = NULL;
    } else
        d->policy = *p;
    return finish(d, e);
}
const axp2101_driver_t axp2101_driver = {"AXP2101", open_device};
int axp2101_close(axp2101_t *d)
{
    int e = lock(d);
    if (e)
        return e;
    d->bus = NULL;
    d->ops = NULL;
    return finish(d, 0);
}
static int enter(axp2101_t *d)
{
    int e = lock(d);
    if (e)
        return e;
    return d->bus && !d->shutdown ? 0 : finish(d, STATE);
}
int axp2101_rail(axp2101_t *d, uint32_t r, uint32_t mv, bool on, uint32_t ms)
{
    if (r >= AXP_RAILS)
        return INVALID;
    int e = enter(d);
    if (e)
        return e;
    axp2101_limit_t l = d->policy.rails[r];
    if (!l.min_mv || (on ? (mv < l.min_mv || mv > l.max_mv || mv % 100) : (mv || !l.may_disable)))
        return finish(d, INVALID);
    uint8_t bit = outputs[r].bit, reg = outputs[r].reg, enabled, sample;
    e = recover(d, ms);
    if (!e)
        e = read_reg(d, ENABLE, &enabled, ms);
    if (!e)
        e = read_reg(d, ENABLE, &sample, ms);
    if (e)
        return finish(d, e);
    if (enabled != sample)
        return finish(d, BAD);
    if (!on)
        return finish(d, change(d, ENABLE, enabled, enabled & ~bit, ms));
    uint8_t old;
    e = read_reg(d, reg, &old, ms);
    if (e)
        return finish(d, e);
    uint8_t next = (old & 0xe0) | ((mv - 500) / 100);
    if (enabled & bit)
        return finish(d, old == next ? 0 : STATE);
    // A matching selector read alone cannot authorize powering the load.
    e = write_verified(d, reg, old, next, ms);
    if (!e)
        e = change(d, ENABLE, enabled, enabled | bit, ms);
    return finish(d, e);
}
static int battery(axp2101_t *d, uint8_t status, uint32_t ms)
{
    if (status & 0xc0)
        return BAD;
    if (!(status & 8))
        return XIAOTAI_ERR_NOT_FOUND;
    uint8_t detect;
    int e = read_reg(d, 0x68, &detect, ms);
    if (e)
        return e;
    return detect == 1 ? 0 : STATE;
}
int axp2101_charge_limit(axp2101_t *d, uint32_t ma, uint32_t ms)
{
    int e = enter(d);
    if (e)
        return e;
    if (!d->policy.max_charge_ma || ma > d->policy.max_charge_ma || (ma && ma < 100) ||
        ma % (ma <= 200 ? 25 : 100))
        return finish(d, INVALID);
    unsigned code = ma <= 200 ? ma / 25 : 8 + (ma - 200) / 100;
    uint8_t status, old;
    e = recover(d, ms);
    if (!e)
        e = read_reg(d, 0, &status, ms);
    if (!e)
        e = battery(d, status, ms);
    if (!e)
        e = read_reg(d, ICC, &old, ms);
    // Leaving ICC=0 can resume charge if the charger module is armed.
    if (!e && ma && !(old & 31)) {
        uint8_t modules;
        e = read_reg(d, 0x18, &modules, ms);
        if (!e && (modules & 2))
            e = STATE;
    }
    if (!e)
        e = change(d, ICC, old, (old & 0xe0) | code, ms);
    return finish(d, e);
}
int axp2101_read(axp2101_t *d, uint32_t field, uint32_t *out, uint32_t ms)
{
    if (!out || field > AXP_CHARGE_PHASE)
        return INVALID;
    int e = enter(d);
    if (e)
        return e;
    uint8_t s, v;
    e = read_reg(d, 0, &s, ms);
    if (!e && (s & 0xc0))
        e = BAD;
    if (!e && field != AXP_VBUS_GOOD)
        e = battery(d, s, ms);
    if (e)
        return finish(d, e);
    uint32_t value = 0;
    switch (field) {
    case AXP_VBUS_GOOD:
        value = !!(s & 32);
        break;
    case AXP_PERCENT:
        e = read_reg(d, 0x18, &v, ms);
        if (!e && (!(v & 8) || (v & 0xf0)))
            e = STATE;
        if (!e)
            e = read_reg(d, 0xa4, &v, ms);
        if (!e && v > 100)
            e = BAD;
        if (!e)
            value = v;
        break;
    case AXP_CHARGE_PHASE:
        e = read_reg(d, 1, &v, ms);
        if (!e && ((v & 0x80) || (v & 0x60) == 0x60 || (v & 7) > 5))
            e = BAD;
        if (!e)
            value = v & 7;
        break;
    case AXP_VBAT_MV: {
        e = read_reg(d, 0x30, &v, ms);
        if (!e && (!(v & 1) || (v & 0xc0)))
            e = STATE;
        uint8_t r = 0x34, raw[2];
        if (!e)
            e = d->ops->transfer(d->bus, 0x34, &r, 1, raw, 2, ms);
        if (!e) {
            value = raw[0] * 256u + raw[1];
            if (value < 2500 || value > 4500)
                e = BAD;
        }
        break;
    }
    }
    if (!e)
        *out = value;
    return finish(d, e);
}
int axp2101_power_off(axp2101_t *d, uint32_t ms)
{
    int e = enter(d);
    if (e)
        return e;
    uint8_t old;
    e = recover(d, ms);
    if (!e)
        e = read_reg(d, COMMON, &old, ms);
    if (!e && (old & 0xc3))
        e = STATE;
    if (!e) {
        d->shutdown = true;
        e = write_reg(d, COMMON, old | 1, ms);
    }
    return finish(d, e);
}
