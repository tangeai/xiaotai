// SPDX-License-Identifier: MIT
#include "ch422g.h"
#include "xiaotai/port/atomic.h"
#include <stddef.h>

/* WCH CH422 sections 6.1-6.4: the command is the address, not a prefix. */
enum { WR_SET = 0x24, WR_IO = 0x38, WR_OC = 0x23, RD_IO = 0x26,
       SLEEP_BIT = 0x80 };

static bool valid(const ch422g_config_t *cfg)
{
    return cfg && cfg->io <= 255 && cfg->oc <= 15 &&
           !(cfg->mode & ~(uint32_t)(CH422G_IO_OE | CH422G_A_SCAN | CH422G_OD_EN)) &&
           (!(cfg->mode & CH422G_A_SCAN) || (cfg->mode & CH422G_IO_OE));
}

static int finish(ch422g_t *d, int error)
{
    atomic_store(&d->busy, false);
    return error;
}

static int enter(ch422g_t *d, enum ch422g_state required)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    if (d->state == required) return 0;
    return finish(d, required == CH422G_CLOSED ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE);
}

static int send(ch422g_t *d, unsigned address, uint8_t data, uint32_t ms)
{
    return d->ops->transfer(d->bus, address, &data, 1, NULL, 0, ms);
}

static int apply(ch422g_t *d, const ch422g_config_t *cfg, uint32_t ms)
{
    /* Even a failed enable may have reached the device. Stop scanning and
     * disable IO before touching either latch, including during rollback. */
    int err = send(d, WR_SET, CH422G_OD_EN, ms);
    unsigned slots = cfg->mode & CH422G_A_SCAN ? 4 : 1;
    for (unsigned i = 0; !err && i < slots; i++) err = send(d, WR_IO + i, cfg->io, ms);
    if (!err) err = send(d, WR_OC, cfg->oc, ms);
    if (!err) err = send(d, WR_SET, cfg->mode, ms);
    return err;
}

static void detach(ch422g_t *d)
{
    d->state = CH422G_CLOSED;
    d->bus = NULL;
    d->ops = NULL;
    d->shadow = (ch422g_config_t){0};
}

static int initialize(ch422g_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                      const ch422g_config_t *cfg, uint32_t ms)
{
    if (!query || !bus || !valid(cfg)) return XIAOTAI_ERR_INVALID_ARG;
    int err = enter(d, CH422G_CLOSED);
    if (err) return err;
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 1 ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t) || !cap->ops)
        return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->transfer) return finish(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->ops = ops;
    d->bus = bus;
    err = apply(d, cfg, ms);
    if (err) {
        /* No previous shadow on open. Best effort return to released pins. */
        if (!send(d, WR_SET, CH422G_OD_EN, ms)) send(d, WR_OC, 15, ms);
        detach(d);
    } else {
        d->shadow = *cfg;
        d->state = CH422G_ACTIVE;
    }
    return finish(d, err);
}

const ch422g_driver_t ch422g_driver = {"CH422G", initialize};

int ch422g_configure(ch422g_t *d, const ch422g_config_t *cfg, uint32_t ms)
{
    if (!valid(cfg)) return XIAOTAI_ERR_INVALID_ARG;
    int err = enter(d, CH422G_ACTIVE);
    if (err) return err;
    err = apply(d, cfg, ms);
    if (!err) d->shadow = *cfg;
    else if (apply(d, &d->shadow, ms)) d->state = CH422G_CLOSE_ONLY;
    return finish(d, err);
}

int ch422g_read(ch422g_t *d, uint32_t *pins, uint32_t ms)
{
    if (!pins) return XIAOTAI_ERR_INVALID_ARG;
    int err = enter(d, CH422G_ACTIVE);
    if (err) return err;
    if (d->shadow.mode & CH422G_A_SCAN) return finish(d, XIAOTAI_ERR_INVALID_STATE);
    uint8_t value;
    err = d->ops->transfer(d->bus, RD_IO, NULL, 0, &value, 1, ms);
    if (!err) *pins = value;
    return finish(d, err);
}

/* A timeout does not prove the write was lost. Restore the old byte or
 * prohibit all further access based on potentially stale state. */
static int replace(ch422g_t *d, unsigned address, uint8_t old, uint8_t next, uint32_t ms)
{
    int err = send(d, address, next, ms);
    if (err && send(d, address, old, ms)) d->state = CH422G_CLOSE_ONLY;
    return err;
}

int ch422g_write(ch422g_t *d, enum ch422g_bank bank, uint32_t mask, uint32_t levels, uint32_t ms)
{
    if ((bank != CH422G_IO && bank != CH422G_OC) || !mask ||
        mask > (bank == CH422G_IO ? 255u : 15u) || (levels & ~mask))
        return XIAOTAI_ERR_INVALID_ARG;
    int err = enter(d, CH422G_ACTIVE);
    if (err) return err;
    if ((d->shadow.mode & CH422G_A_SCAN) ||
        (bank == CH422G_IO && !(d->shadow.mode & CH422G_IO_OE)))
        return finish(d, XIAOTAI_ERR_INVALID_STATE);
    uint32_t *latch = bank == CH422G_IO ? &d->shadow.io : &d->shadow.oc;
    uint32_t next = (*latch & ~mask) | levels;
    err = replace(d, bank == CH422G_IO ? WR_IO : WR_OC, *latch, next, ms);
    if (!err) *latch = next;
    return finish(d, err);
}

int ch422g_write_pin(ch422g_t *d, enum ch422g_bank bank, uint32_t pin, uint32_t level, uint32_t ms)
{
    if (pin >= (bank == CH422G_IO ? 8u : 4u) || level > 1) return XIAOTAI_ERR_INVALID_ARG;
    return ch422g_write(d, bank, 1u << pin, level << pin, ms);
}

static int power(ch422g_t *d, bool sleep, uint32_t ms)
{
    int err = enter(d, sleep ? CH422G_ACTIVE : CH422G_SLEEP);
    if (err) return err;
    uint8_t mode = d->shadow.mode;
    err = replace(d, WR_SET, sleep ? mode : mode | SLEEP_BIT, sleep ? mode | SLEEP_BIT : mode, ms);
    if (!err) d->state = sleep ? CH422G_SLEEP : CH422G_ACTIVE;
    return finish(d, err);
}

int ch422g_sleep(ch422g_t *d, uint32_t ms) { return power(d, true, ms); }
int ch422g_wake(ch422g_t *d, uint32_t ms) { return power(d, false, ms); }

int ch422g_close(ch422g_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_exchange(&d->busy, true)) return XIAOTAI_ERR_BUSY;
    detach(d);
    return finish(d, 0);
}
