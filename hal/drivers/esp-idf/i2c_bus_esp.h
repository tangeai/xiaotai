// SPDX-License-Identifier: MIT
#pragma once
/* ESP-IDF, inside hal/drivers only: bus-level serialization and locked I2C
 * device operations on xiaotai_i2c_bus_t. Keeps every I2C transaction, device
 * add, and device remove on a shared controller strictly mutually exclusive so
 * ESP-IDF's i2c_master_bus_rm_device() never collides with an in-flight
 * transfer on the same bus. Plain C header (no vendor SDK or RTOS headers). */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "xiaotai/drivers/i2c_bus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Acquires / releases the per-bus mutex (non-recursive).
 * Lock ordering invariant: never acquire higher-level locks (display busy,
 * board expander lock, audio state lock) while holding the I2C bus lock. */
xiaotai_err_t xiaotai_i2c_bus_esp_lock(xiaotai_i2c_bus_t *bus);
void xiaotai_i2c_bus_esp_unlock(xiaotai_i2c_bus_t *bus);

/* Locked device lifecycle and transfers on bus (opaque native i2c_master_dev_handle_t).
 * xiaotai_i2c_bus_esp_rm_device() transfers ownership of dev to bus: if
 * i2c_master_bus_rm_device() fails, bus logs and returns the error while
 * retaining dev in an internal pending-retirement queue so subsequent locked
 * bus operations and xiaotai_i2c_bus_esp_release_cached() retry removal until
 * reclaimed, preventing handle leaks. */
xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev);
xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev);
xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms);
xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms);

/* Retries any pending retired handles and releases persistent cached device
 * handles (e.g., PCA9557 / SSD1306) under the bus lock. Any handle whose
 * i2c_master_bus_rm_device() fails is preserved in place for a later retry. */
xiaotai_err_t xiaotai_i2c_bus_esp_release_cached(xiaotai_i2c_bus_t *bus);

#ifdef __cplusplus
}
#endif
