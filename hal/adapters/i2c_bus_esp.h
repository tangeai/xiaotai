// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Compatibility tokens for existing drivers. Only the adapter owns the
 * public device handle. Removal consumes the token, including on failure. */
xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev);
xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev);
xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms);
xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms);

xiaotai_err_t xiaotai_i2c_bus_esp_release_cached(xiaotai_i2c_bus_t *bus);

#ifdef __cplusplus
}
#endif
