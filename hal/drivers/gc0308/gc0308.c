// SPDX-License-Identifier: MIT
#include "gc0308.h"
#include "settings.h"
#include "xiaotai/port/os.h"
#include <stddef.h>

enum { ADDRESS = 0x21, PAGE = 0xfe, ANALOG = 0x1a, OUTPUT = 0x25, IO_MS = 50 };

static int write_reg(gc0308_t *d, uint8_t reg, uint8_t value)
{
    uint8_t tx[] = {reg, value};
    return d->ops->transfer(d->bus, ADDRESS, tx, sizeof tx, NULL, 0, IO_MS);
}

static int read_reg(gc0308_t *d, uint8_t reg, uint8_t *value)
{
    return d->ops->transfer(d->bus, ADDRESS, &reg, 1, value, 1, IO_MS);
}

static int power(gc0308_t *d, bool idle)
{
    d->state = GC0308_CLOSE_ONLY;
    int err = write_reg(d, PAGE, 0);
    if (err)
        return err;

    // Disable pins before sleep, enable only after the analog block wakes.
    int output_err = idle ? write_reg(d, OUTPUT, 0) : 0;
    uint8_t mode;
    err = read_reg(d, ANALOG, &mode);
    if (!err)
        err = write_reg(d, ANALOG, idle ? (mode | 1) : (mode & 0xfe));
    if (output_err)
        return output_err;
    if (!err && !idle)
        err = write_reg(d, OUTPUT, 0x0f);
    if (!err)
        d->state = idle ? GC0308_IDLE : GC0308_ACTIVE;
    return err;
}

int gc0308_close(gc0308_t *d)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == GC0308_ACTIVE || d->state == GC0308_CLOSE_ONLY) {
        int err = power(d, true);
        if (err)
            return err;
    }
    *d = (gc0308_t){0};
    return XIAOTAI_OK;
}

int gc0308_standby(gc0308_t *d, bool idle)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != GC0308_IDLE && d->state != GC0308_ACTIVE)
        return XIAOTAI_ERR_INVALID_STATE;
    if ((d->state == GC0308_IDLE) == idle)
        return XIAOTAI_OK;
    return power(d, idle);
}

static int sensor_open(gc0308_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus)
{
    if (!d || !query || !bus)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != GC0308_CLOSED)
        return XIAOTAI_ERR_INVALID_STATE;

    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof *cap || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != 1 || cap->limit < 2 || cap->ops_size < sizeof *d->ops || !cap->ops)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    gc0308_t probe = {.ops = cap->ops, .bus = bus};
    if (!probe.ops->transfer)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    uint8_t id;
    int err = write_reg(&probe, PAGE, 0);
    if (!err)
        err = read_reg(&probe, 0, &id);
    if (err)
        return err;
    if (id != 0x9b)
        return XIAOTAI_ERR_INVALID_RESPONSE;

    *d = probe;
    d->state = GC0308_CLOSE_ONLY;
    err = write_reg(d, PAGE, 0x80);
    xiaotai_delay_ms(5);
    for (size_t i = 0; !err && i < sizeof qvga_yuyv / sizeof qvga_yuyv[0]; ++i)
        err = write_reg(d, qvga_yuyv[i][0], qvga_yuyv[i][1]);
    if (!err)
        err = power(d, false);
    if (err)
        (void)gc0308_close(d); // Preserve first error; failed cleanup remains retryable.
    return err;
}

const gc0308_driver_t gc0308_driver = {"GC0308", sensor_open};
