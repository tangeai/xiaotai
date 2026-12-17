// SPDX-License-Identifier: MIT
#pragma once
/* A shared I2C master bus, opened once by the board and lent to the drivers of
 * the chips on it (touch, codec, camera control). Plain C: pins are numbers,
 * the platform's handle stays inside the driver. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_i2c_bus xiaotai_i2c_bus_t;

typedef struct {
    int port;          /* controller number */
    int sda_pin, scl_pin;
    uint32_t hz;       /* default speed of devices on the bus */
    bool pullup;       /* enable the internal pull-ups */
} xiaotai_i2c_bus_config_t;

/* [board] Opens the bus; *out lives for the whole run. */
xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *config, xiaotai_i2c_bus_t **out);
/* [any] XIAOTAI_OK when a device acknowledges address (7-bit). */
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address);
/* [board] Writes size bytes (a register and its value, say) to the device at
 * address (7-bit) at the bus speed, for a small chip the board sets once (an
 * I/O expander). XIAOTAI_ERR_NOT_FOUND when it does not acknowledge. */
xiaotai_err_t xiaotai_i2c_bus_write(xiaotai_i2c_bus_t *bus, uint8_t address, const uint8_t *data, size_t size);
/* [any] Controller number the bus was opened on; -1: none. */
int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *bus);
/* [any] Speed devices on this bus are added with. */
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus);
/* [driver] The platform's bus handle, for drivers on the same platform only
 * (ESP-IDF: i2c_master_bus_handle_t). */
void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *bus);

#ifdef __cplusplus
}
#endif
