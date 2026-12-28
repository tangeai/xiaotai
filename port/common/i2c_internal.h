// SPDX-License-Identifier: MIT
#pragma once
#include "bus_internal.h"

// Pure pin validation runs before taking any lock or claiming a route.
bool i2c_valid_pin(uint32_t pin);

// All native I/O callbacks run with the controller locked. A failed remove or
// stop must leave the resource owned by the caller.
typedef struct {
    uint32_t address, hz;
    void *native;
} bus_i2c_device;

int i2c_default_route(uint32_t port, xiaotai_i2c_config_t *route);
int i2c_start(const xiaotai_i2c_config_t *route);
int i2c_stop(uint32_t port);
int i2c_attach(uint32_t port, bus_i2c_device *dev);
int i2c_detach(bus_i2c_device *dev);
int i2c_wire(uint32_t port, const bus_i2c_device *dev, const uint8_t *tx, uint32_t n,
             uint8_t *rx, uint32_t m, uint32_t ms);
int i2c_ping(uint32_t port, uint32_t addr, uint32_t hz, uint32_t ms);
bool i2c_idle(const xiaotai_i2c_config_t *route);
int i2c_reset(uint32_t port);

// CSI keeps its binding across streams. A successful begin holds the bus until end.
int i2c_csi_begin(uint32_t port);
void i2c_csi_end(uint32_t port, bool bind);
void bus_release_i2c_pins(uint32_t sda, uint32_t scl);
