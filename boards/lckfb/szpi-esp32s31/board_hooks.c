// SPDX-License-Identifier: MIT
#include "xiaotai/port/chip.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"

// The PMU is on LP I2C, not the shared peripheral bus passed to init.
extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

enum { TG28 = 0x34, POWER = 0x90, V33 = 28, VOLTAGE = 31 };

static int update(const xiaotai_i2c_ops_t *io, xiaotai_i2c_t *dev, uint8_t reg, uint8_t value)
{
    const uint8_t data[] = {reg, value};
    int err = io->transfer(dev, TG28, data, 2, NULL, 0, 100);
    if (err) return err;
    uint8_t actual;
    err = io->transfer(dev, TG28, data, 1, &actual, 1, 100);
    if (err) return err;
    return actual == value ? 0 : XIAOTAI_ERR_INVALID_RESPONSE;
}

static int supply(const xiaotai_i2c_ops_t *io, xiaotai_i2c_t *dev, uint8_t reg, uint8_t enable)
{
    uint8_t state, level;
    const uint8_t power = POWER;
    int err = io->transfer(dev, TG28, &power, 1, &state, 1, 100);
    if (err) return err;
    err = io->transfer(dev, TG28, &reg, 1, &level, 1, 100);
    if (err) return err;
    if ((level & VOLTAGE) != V33) {
        // Never change a live rail inherited from another image.
        if (state & enable) return XIAOTAI_ERR_INVALID_STATE;
        err = update(io, dev, reg, (level & ~VOLTAGE) | V33);
        if (err) return err;
    }
    if (!(state & enable)) err = update(io, dev, POWER, state | enable);
    if (!err) xiaotai_delay_ms(20);
    return err;
}

enum action { INIT, PA_ON, PA_OFF };

static int power(enum action action)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_I2C);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_I2C ||
        cap->major != XIAOTAI_I2C_API_VERSION_MAJOR || cap->minor < 1 ||
        !(cap->features & XIAOTAI_I2C_SHARED) || cap->limit < 2 ||
        cap->ops_size < sizeof(xiaotai_i2c_shared_ops_t)) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_i2c_shared_ops_t *ops = cap->ops;
    if (!ops || !ops->open_config || !ops->base.transfer || !ops->base.close)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_i2c_config_t route = {sizeof(route), 2, 7, 6, 100000, 1};
    xiaotai_i2c_t *pmu;
    int err = ops->open_config(&route, &pmu);
    if (err) return err;
    if (action == INIT) {
        err = supply(&ops->base, pmu, 0x97, 0x20);           // LCD and touch
        if (!err) err = supply(&ops->base, pmu, 0x96, 0x10); // Codec and microphones
    } else if (action == PA_ON) {
        err = supply(&ops->base, pmu, 0x95, 0x08); // ALDO4 after mute and PA_CTRL low
    } else {
        const uint8_t reg = POWER;
        uint8_t state;
        err = ops->base.transfer(pmu, TG28, &reg, 1, &state, 1, 100);
        if (!err && (state & 0x08)) err = update(&ops->base, pmu, POWER, state & ~0x08);
    }
    int close_err = ops->base.close(pmu);
    return err ? err : close_err;
}

int xiaotai_board_hook_init(xiaotai_i2c_bus_t *bus)
{
    (void)bus;
    return power(INIT);
}

int xiaotai_board_hook_amp_power(void *ctx, bool on)
{
    (void)ctx;
    return power(on ? PA_ON : PA_OFF);
}
