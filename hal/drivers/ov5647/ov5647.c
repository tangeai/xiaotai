// SPDX-License-Identifier: MIT
#include "ov5647.h"
#include <stddef.h>

enum { ADDRESS = 0x36, MODE_SELECT = 0x0100, RESET = 0x0103 };

static int read_reg(ov5647_t *d, uint16_t reg, uint8_t *value, uint32_t ms)
{
    uint8_t tx[] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    return d->ops->transfer(d->bus, ADDRESS, tx, sizeof(tx), value, 1, ms);
}

static int write_reg(ov5647_t *d, uint16_t reg, uint8_t value, uint32_t ms)
{
    uint8_t tx[] = {(uint8_t)(reg >> 8), (uint8_t)reg, value};
    return d->ops->transfer(d->bus, ADDRESS, tx, sizeof(tx), NULL, 0, ms);
}

int ov5647_close(ov5647_t *d, uint32_t ms)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state == OV5647_STREAMING || d->state == OV5647_CLOSE_ONLY) {
        d->state = OV5647_CLOSE_ONLY;
        int err = write_reg(d, MODE_SELECT, 0, ms);
        if (err)
            return err;
    }
    *d = (ov5647_t){0};
    return 0;
}

int ov5647_stream(ov5647_t *d, bool enable, uint32_t ms)
{
    if (!d)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != OV5647_STANDBY && d->state != OV5647_STREAMING)
        return XIAOTAI_ERR_INVALID_STATE;
    if ((d->state == OV5647_STREAMING) == enable)
        return 0;
    int err = write_reg(d, MODE_SELECT, enable, ms);
    if (err) {
        d->state = OV5647_CLOSE_ONLY;
        // Only a failed start needs rollback; a failed stop already tried standby.
        if (enable)
            ov5647_close(d, ms);
        return err;
    }
    d->state = enable ? OV5647_STREAMING : OV5647_STANDBY;
    return 0;
}

static int open_sensor(ov5647_t *d, xiaotai_chip_query_t query, xiaotai_i2c_t *bus,
                       void (*delay_ms)(uint32_t), uint32_t gain, uint32_t ms)
{
    if (!d || !query || !bus || !delay_ms || gain < 0x10 || gain > 0x3ff)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->state != OV5647_CLOSED)
        return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 3 || !cap->ops ||
        cap->ops_size < sizeof(xiaotai_i2c_ops_t))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    ov5647_t sensor = {.bus = bus, .ops = cap->ops};
    if (!sensor.ops->transfer)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    uint8_t hi, lo;
    int err = read_reg(&sensor, 0x300a, &hi, ms);
    if (!err)
        err = read_reg(&sensor, 0x300b, &lo, ms);
    if (err)
        return err;
    if (hi != 0x56 || lo != 0x47)
        return XIAOTAI_ERR_INVALID_RESPONSE;

    *d = sensor;
    d->state = OV5647_CLOSE_ONLY;
    const struct {
        uint16_t reg;
        uint8_t value;
    } init[] = {
        {MODE_SELECT, 0}, {RESET, 1},
        {0x3a18, (uint8_t)(gain >> 8)}, {0x3a19, (uint8_t)gain},
    };
    for (size_t i = 0; i < sizeof(init) / sizeof(init[0]); ++i) {
        err = write_reg(d, init[i].reg, init[i].value, ms);
        // A timeout can occur after reset took effect.
        if (init[i].reg == RESET)
            delay_ms(10);
        if (err) {
            // Preserve the first error; failed standby leaves close retryable.
            ov5647_close(d, ms);
            return err;
        }
    }
    d->state = OV5647_STANDBY;
    return 0;
}

const ov5647_driver_t ov5647_driver = {.model = "ov5647", .open = open_sensor};
