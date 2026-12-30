// SPDX-License-Identifier: MIT
#include "sc2336.h"
#include <stddef.h>

// SC2336 SCCB register map: 16-bit big-endian index, 8-bit data.
enum { ADDRESS = 0x30, ID_HIGH = 0x3107, ID_LOW = 0x3108, STREAM = 0x0100 };

static xiaotai_err_t read_id(const xiaotai_i2c_ops_t *ops, xiaotai_i2c_t *bus,
                             uint16_t reg, uint8_t *value, uint32_t ms)
{
    const uint8_t index[] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    return ops->transfer(bus, ADDRESS, index, sizeof(index), value, 1, ms);
}

static xiaotai_err_t write_stream(sc2336_t *dev, bool enable, uint32_t ms)
{
    const uint8_t data[] = {STREAM >> 8, STREAM & 0xff, enable};
    xiaotai_err_t err = dev->ops->transfer(dev->bus, ADDRESS, data, sizeof(data), NULL, 0, ms);
    dev->state = err ? SC2336_RECOVER : (enable ? SC2336_RUNNING : SC2336_STANDBY);
    return err;
}

static xiaotai_err_t open_sensor(sc2336_t *dev, xiaotai_chip_query_t query,
                                 xiaotai_i2c_t *bus, uint32_t ms)
{
    if (!dev || !query || !bus)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state != SC2336_CLOSED)
        return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_chip_cap_t *cap = query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->limit < 3 ||
        !cap->ops || cap->ops_size < sizeof(xiaotai_i2c_ops_t))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_i2c_ops_t *ops = cap->ops;
    if (!ops->transfer)
        return XIAOTAI_ERR_NOT_SUPPORTED;

    uint8_t high, low;
    xiaotai_err_t err = read_id(ops, bus, ID_HIGH, &high, ms);
    if (!err)
        err = read_id(ops, bus, ID_LOW, &low, ms);
    if (err)
        return err;
    if (high != 0xcb || low != 0x3a)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    dev->bus = bus;
    dev->ops = ops;
    return write_stream(dev, false, ms);
}

const sc2336_driver_t sc2336_driver = {"SC2336", open_sensor};

xiaotai_err_t sc2336_set_stream(sc2336_t *dev, bool enable, uint32_t ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state != SC2336_STANDBY && dev->state != SC2336_RUNNING)
        return XIAOTAI_ERR_INVALID_STATE;
    if (enable == (dev->state == SC2336_RUNNING))
        return XIAOTAI_OK;
    return write_stream(dev, enable, ms);
}

xiaotai_err_t sc2336_close(sc2336_t *dev, uint32_t ms)
{
    if (!dev)
        return XIAOTAI_ERR_INVALID_ARG;
    if (dev->state == SC2336_RUNNING || dev->state == SC2336_RECOVER) {
        xiaotai_err_t err = write_stream(dev, false, ms);
        if (err)
            return err;
    }
    *dev = (sc2336_t){0};
    return XIAOTAI_OK;
}
