// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/chip.h"
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);
// Assembly only, before any opens. Use physical controller numbers. Routes
// and low-speed timer/channel pairs 0..3 used by PWM must be dedicated to
// this port. Do not register a controller still owned by a legacy driver.
// Physical topology is an assembly fact. Neither a free controller nor an
// idle SDA/SCL sample proves that there is no other master on the wires.
typedef enum {
    BUS_I2C_UNKNOWN = 0,
    BUS_I2C_SINGLE_MASTER = 1,
    BUS_I2C_MULTI_MASTER = 2
} bus_i2c_topology;

static inline int bus_check_topology(bus_i2c_topology topology)
{
    return topology == BUS_I2C_SINGLE_MASTER ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
}
int bus_route_i2c(uint32_t port, int sda, int scl, bus_i2c_topology topology);
int bus_route_spi(uint32_t port, int mosi, int miso, int clk);
