// SPDX-License-Identifier: MIT
/* xiaotai/drivers/gpio_expander_pca9557.h on the PCA9557 driver
 * (hal/drivers/pca9557/) over the serialized shared I2C bus. The driver
 * refuses overlapping calls, so each expander has a mutex in front of it. */
#include "xiaotai/drivers/gpio_expander_pca9557.h"

#include <stddef.h>
#include <string.h>

#include "../drivers/esp-idf/i2c_bus_esp.h"
#include "../drivers/pca9557/pca9557.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/chip.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"

enum {
    EXPANDER_SLOTS = 2,
    EXPANDER_LINES = 8,
    EXPANDER_BUS_HZ_MAX = 400000,
    EXPANDER_TRANSFER_MS = 100,
};

struct xiaotai_gpio_expander_pca9557 {
    atomic_bool allocated;
    xiaotai_i2c_bus_t *bus;
    void *dev;
    uint8_t address, outputs;
    xiaotai_mutex_t lock;
    pca9557_t chip;
};

static xiaotai_gpio_expander_pca9557_t s_expanders[EXPANDER_SLOTS];

/* The driver's bus endpoint is the expander itself, already on the bus. Each
 * transfer has a limit of its own. The turn on the bus has none, as for the
 * other devices there, so a busy bus delays a switch and never fails it. */
static xiaotai_err_t bus_transfer(xiaotai_i2c_t *handle, uint32_t address, const uint8_t *tx, uint32_t tx_bytes,
                                  uint8_t *rx, uint32_t rx_bytes, uint32_t timeout_ms)
{
    const xiaotai_gpio_expander_pca9557_t *e = (const xiaotai_gpio_expander_pca9557_t *)handle;
    (void)timeout_ms;
    if (address != e->address) return XIAOTAI_ERR_INVALID_ARG;
    return rx_bytes ? xiaotai_i2c_bus_esp_transmit_receive(e->bus, e->dev, tx, tx_bytes, rx, rx_bytes,
                                                           EXPANDER_TRANSFER_MS)
                    : xiaotai_i2c_bus_esp_transmit(e->bus, e->dev, tx, tx_bytes, EXPANDER_TRANSFER_MS);
}

static const xiaotai_chip_cap_t *bus_query(uint32_t id)
{
    static const xiaotai_i2c_ops_t ops = {.transfer = bus_transfer};
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C,
        .major = XIAOTAI_I2C_API_VERSION_MAJOR, .minor = XIAOTAI_I2C_API_VERSION_MINOR,
        .patch = XIAOTAI_I2C_API_VERSION_PATCH, .limit = 2, .ops_size = sizeof(ops), .ops = &ops,
    };
    return id == XIAOTAI_CHIP_I2C ? &cap : NULL;
}

static xiaotai_err_t start(xiaotai_gpio_expander_pca9557_t *e, const xiaotai_gpio_expander_pca9557_config_t *config)
{
    e->bus = config->bus;
    e->address = config->address;
    e->outputs = config->outputs;
    memset(&e->chip, 0, sizeof(e->chip));
    xiaotai_err_t err = xiaotai_mutex_init(&e->lock);
    if (err != XIAOTAI_OK) return err;
    err = xiaotai_i2c_bus_esp_add_device(e->bus, e->address, xiaotai_i2c_bus_hz(e->bus), &e->dev);
    if (err == XIAOTAI_OK) {
        const pca9557_config_t chip = {.address = e->address, .outputs = e->outputs, .levels = config->levels};
        /* A warm reset can interrupt a transfer while the expander stays
         * powered. On NACK or timeout, replay from tri-state, not just the
         * last write. The driver clears its bus binding on failed open. */
        for (unsigned attempt = 0; attempt < 3; ++attempt) {
            if (attempt) xiaotai_delay_ms(5);
            err = pca9557_driver.open(&e->chip, bus_query, (xiaotai_i2c_t *)e, &chip, XIAOTAI_WAIT_FOREVER);
            if (err != XIAOTAI_ERR_INVALID_RESPONSE && err != XIAOTAI_ERR_TIMEOUT) break;
        }
        if (err == XIAOTAI_OK) return XIAOTAI_OK;
        (void)xiaotai_i2c_bus_esp_rm_device(e->bus, e->dev);
        e->dev = NULL;
    }
    xiaotai_mutex_deinit(&e->lock);
    return err;
}

xiaotai_err_t xiaotai_gpio_expander_pca9557_open(const xiaotai_gpio_expander_pca9557_config_t *config,
                                                 xiaotai_gpio_expander_pca9557_t **out)
{
    if (!config || !out || !config->bus || config->address < 0x18 || config->address > 0x1f || !config->outputs ||
        (config->levels & ~config->outputs))
        return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t hz = xiaotai_i2c_bus_hz(config->bus);
    if (!hz || hz > EXPANDER_BUS_HZ_MAX) return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0; i < EXPANDER_SLOTS; ++i) {
        xiaotai_gpio_expander_pca9557_t *e = &s_expanders[i];
        if (atomic_exchange(&e->allocated, true)) continue;
        const xiaotai_err_t err = start(e, config);
        if (err == XIAOTAI_OK) *out = e;
        else atomic_store(&e->allocated, false);
        return err;
    }
    return XIAOTAI_ERR_NO_MEM;
}

xiaotai_err_t xiaotai_gpio_expander_pca9557_write(xiaotai_gpio_expander_pca9557_t *expander, uint8_t line, bool high)
{
    if (!expander || line >= EXPANDER_LINES || !(expander->outputs & (1u << line))) return XIAOTAI_ERR_INVALID_ARG;
    if (!xiaotai_mutex_lock(&expander->lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_TIMEOUT;
    const uint32_t mask = 1u << line;
    const xiaotai_err_t err = pca9557_write(&expander->chip, mask, high ? mask : 0u, XIAOTAI_WAIT_FOREVER);
    xiaotai_mutex_unlock(&expander->lock);
    return err;
}
