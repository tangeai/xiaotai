// SPDX-License-Identifier: MIT
// Enable the codec rail on core board V1.0 only, before the shared soft start.
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/power_gpio.h"

xiaotai_err_t xiaotai_board_hook_init(xiaotai_i2c_bus_t *bus)
{
    static const xiaotai_power_gpio_config_t rail = {
        .pin = 60, .active_low = true, .ramp_ms = 50, .ramp_hz = 100000, .ramp_timer = 1, .ramp_channel = 1,
    };
    const int port = xiaotai_i2c_bus_port(bus);
    if (port == 0) {
        /* Only on V1.0. On V1.2 this GPIO is already owned by the I2C controller. */
        static const xiaotai_power_gpio_config_t codec = {.pin = 56};
        const xiaotai_err_t err = xiaotai_power_gpio_on(&codec);
        if (err != XIAOTAI_OK) return err;
    } else if (port != 1) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    return xiaotai_power_gpio_on(&rail);
}
