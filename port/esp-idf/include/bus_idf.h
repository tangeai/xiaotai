// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/chip.h"
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);
// Assembly only, before any opens. Use physical controller numbers. Routes
// and low-speed timer/channel pairs 0..3 used by PWM must be dedicated to
// this port. Do not register a controller still owned by a legacy driver.
int bus_route_i2c(uint32_t port, int sda, int scl);
int bus_route_spi(uint32_t port, int mosi, int miso, int clk);
