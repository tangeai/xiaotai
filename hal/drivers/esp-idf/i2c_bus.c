// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/i2c_bus.h on the I2C master driver with per-bus
 * serialization, persistent cached device handles for xiaotai_i2c_bus_write,
 * and deferred retirement retry if i2c_master_bus_rm_device() ever fails. */
#include "xiaotai/drivers/i2c_bus.h"

#include "driver/i2c_master.h"
#include "i2c_bus_esp.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define PROBE_TIMEOUT_MS 20
#define I2C_BUS_CACHED_DEVICES_MAX 8U
#define I2C_BUS_RETIRED_DEVICES_MAX 16U
#define I2C_BUS_LOG_TAG "i2c_bus"

typedef struct {
    bool used;
    uint8_t address;
    uint32_t hz;
    i2c_master_dev_handle_t handle;
} i2c_cached_dev_t;

struct xiaotai_i2c_bus {
    i2c_master_bus_handle_t handle;
    xiaotai_mutex_t lock;
    uint32_t hz;
    int port;
    i2c_cached_dev_t cache[I2C_BUS_CACHED_DEVICES_MAX];
    i2c_master_dev_handle_t retired[I2C_BUS_RETIRED_DEVICES_MAX];
    size_t active_unmanaged;
    size_t retired_count;
};

static xiaotai_err_t from_esp(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    case ESP_ERR_NOT_FOUND: return XIAOTAI_ERR_NOT_FOUND;
    default: return XIAOTAI_FAIL;
    }
}

static xiaotai_err_t from_esp_io(esp_err_t err)
{
    if (err == ESP_OK) return XIAOTAI_OK;
    if (err == ESP_ERR_TIMEOUT) return XIAOTAI_ERR_TIMEOUT;
    return XIAOTAI_ERR_NOT_FOUND;
}

static bool has_unmanaged_capacity_locked(const xiaotai_i2c_bus_t *bus)
{
    return bus->active_unmanaged + bus->retired_count < I2C_BUS_RETIRED_DEVICES_MAX;
}

static bool enqueue_retired_locked(xiaotai_i2c_bus_t *bus, i2c_master_dev_handle_t dev)
{
    for (size_t i = 0; i < I2C_BUS_RETIRED_DEVICES_MAX; ++i) {
        if (bus->retired[i] == dev) return false;
    }
    for (size_t i = 0; i < I2C_BUS_RETIRED_DEVICES_MAX; ++i) {
        if (!bus->retired[i]) {
            bus->retired[i] = dev;
            ++bus->retired_count;
            return true;
        }
    }
    XIAOTAI_LOGE(I2C_BUS_LOG_TAG, "i2c%d retired device queue full (%u)", bus->port,
                 (unsigned)I2C_BUS_RETIRED_DEVICES_MAX);
    return false;
}

static xiaotai_err_t drain_retired_locked(xiaotai_i2c_bus_t *bus)
{
    if (!bus->retired_count) return XIAOTAI_OK;
    xiaotai_err_t first_err = XIAOTAI_OK;
    for (size_t i = 0; i < I2C_BUS_RETIRED_DEVICES_MAX; ++i) {
        if (!bus->retired[i]) continue;
        const esp_err_t err = i2c_master_bus_rm_device(bus->retired[i]);
        if (err == ESP_OK) {
            bus->retired[i] = NULL;
            --bus->retired_count;
        } else {
            XIAOTAI_LOGE(I2C_BUS_LOG_TAG, "i2c%d retry rm_device failed: 0x%x", bus->port, (unsigned)err);
            if (first_err == XIAOTAI_OK) first_err = from_esp(err);
        }
    }
    return first_err;
}

static xiaotai_err_t rm_device_locked(xiaotai_i2c_bus_t *bus, i2c_master_dev_handle_t dev, bool queue_on_fail)
{
    const esp_err_t err = i2c_master_bus_rm_device(dev);
    if (err != ESP_OK) {
        XIAOTAI_LOGE(I2C_BUS_LOG_TAG, "i2c%d rm_device failed: 0x%x", bus->port, (unsigned)err);
        if (queue_on_fail && enqueue_retired_locked(bus, dev) && bus->active_unmanaged) {
            --bus->active_unmanaged;
        }
        return from_esp(err);
    }
    if (queue_on_fail && bus->active_unmanaged) --bus->active_unmanaged;
    return XIAOTAI_OK;
}

static xiaotai_err_t get_or_add_cached_locked(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz,
                                              i2c_master_dev_handle_t *out_dev, bool *out_ephemeral)
{
    i2c_cached_dev_t *free_slot = NULL;
    for (size_t i = 0; i < I2C_BUS_CACHED_DEVICES_MAX; ++i) {
        if (bus->cache[i].used) {
            if (bus->cache[i].address == address && bus->cache[i].hz == hz) {
                *out_dev = bus->cache[i].handle;
                *out_ephemeral = false;
                return XIAOTAI_OK;
            }
        } else if (!free_slot) {
            free_slot = &bus->cache[i];
        }
    }
    if (!free_slot && !has_unmanaged_capacity_locked(bus)) {
        XIAOTAI_LOGE(I2C_BUS_LOG_TAG, "i2c%d unmanaged capacity full (active=%u retired=%u)",
                     bus->port, (unsigned)bus->active_unmanaged, (unsigned)bus->retired_count);
        return XIAOTAI_ERR_BUSY;
    }
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = hz,
    };
    i2c_master_dev_handle_t device = NULL;
    const esp_err_t err = i2c_master_bus_add_device(bus->handle, &config, &device);
    if (err != ESP_OK) {
        XIAOTAI_LOGE(I2C_BUS_LOG_TAG, "i2c%d add_device 0x%02x failed: 0x%x",
                     bus->port, (unsigned)address, (unsigned)err);
        return err == ESP_ERR_NO_MEM ? XIAOTAI_ERR_NO_MEM : XIAOTAI_FAIL;
    }
    if (free_slot) {
        free_slot->used = true;
        free_slot->address = address;
        free_slot->hz = hz;
        free_slot->handle = device;
        *out_ephemeral = false;
    } else {
        ++bus->active_unmanaged;
        *out_ephemeral = true;
    }
    *out_dev = device;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_lock(xiaotai_i2c_bus_t *bus)
{
    if (!bus) return XIAOTAI_ERR_INVALID_ARG;
    return xiaotai_mutex_lock(&bus->lock, XIAOTAI_WAIT_FOREVER) ? XIAOTAI_OK : XIAOTAI_ERR_TIMEOUT;
}

void xiaotai_i2c_bus_esp_unlock(xiaotai_i2c_bus_t *bus)
{
    if (bus) xiaotai_mutex_unlock(&bus->lock);
}

xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *config, xiaotai_i2c_bus_t **out)
{
    if (!config || !out || config->sda_pin < 0 || config->scl_pin < 0 || !config->hz) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_i2c_bus_t *bus = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*bus));
    if (!bus) return XIAOTAI_ERR_NO_MEM;
    const xiaotai_err_t lock_err = xiaotai_mutex_init(&bus->lock);
    if (lock_err != XIAOTAI_OK) {
        xiaotai_mem_free(bus);
        return lock_err;
    }
    const i2c_master_bus_config_t native = {
        .i2c_port = config->port, .sda_io_num = config->sda_pin, .scl_io_num = config->scl_pin,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = config->pullup,
    };
    const esp_err_t err = i2c_new_master_bus(&native, &bus->handle);
    if (err != ESP_OK) {
        xiaotai_mutex_deinit(&bus->lock);
        xiaotai_mem_free(bus);
        return err == ESP_ERR_NO_MEM ? XIAOTAI_ERR_NO_MEM : XIAOTAI_FAIL;
    }
    bus->hz = config->hz;
    bus->port = config->port;
    *out = bus;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address)
{
    if (!bus || address > 0x7f) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(bus);
    if (lock_err != XIAOTAI_OK) return lock_err;
    (void)drain_retired_locked(bus);
    const esp_err_t err = i2c_master_probe(bus->handle, address, PROBE_TIMEOUT_MS);
    xiaotai_i2c_bus_esp_unlock(bus);
    /* Only an explicit NACK means this address is absent. */
    return from_esp(err);
}

xiaotai_err_t xiaotai_i2c_bus_write(xiaotai_i2c_bus_t *bus, uint8_t address, const uint8_t *data, size_t size)
{
    if (!bus || address > 0x7f || !data || !size) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(bus);
    if (lock_err != XIAOTAI_OK) return lock_err;
    (void)drain_retired_locked(bus);
    i2c_master_dev_handle_t device = NULL;
    bool ephemeral = false;
    xiaotai_err_t result = get_or_add_cached_locked(bus, address, bus->hz, &device, &ephemeral);
    if (result == XIAOTAI_OK) {
        const esp_err_t tx_err = i2c_master_transmit(device, data, size, PROBE_TIMEOUT_MS);
        result = from_esp_io(tx_err);
        if (ephemeral) {
            const xiaotai_err_t rm_err = rm_device_locked(bus, device, true);
            if (result == XIAOTAI_OK && rm_err != XIAOTAI_OK) result = rm_err;
        }
    }
    xiaotai_i2c_bus_esp_unlock(bus);
    return result;
}

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev)
{
    if (!bus || address > 0x7f || !out_dev) return XIAOTAI_ERR_INVALID_ARG;
    *out_dev = NULL;
    const uint32_t speed = hz ? hz : bus->hz;
    if (!speed) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(bus);
    if (lock_err != XIAOTAI_OK) return lock_err;
    (void)drain_retired_locked(bus);
    if (!has_unmanaged_capacity_locked(bus)) {
        XIAOTAI_LOGE(I2C_BUS_LOG_TAG, "i2c%d unmanaged capacity full (active=%u retired=%u)",
                     bus->port, (unsigned)bus->active_unmanaged, (unsigned)bus->retired_count);
        xiaotai_i2c_bus_esp_unlock(bus);
        return XIAOTAI_ERR_BUSY;
    }
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = address,
        .scl_speed_hz = speed,
    };
    i2c_master_dev_handle_t device = NULL;
    const esp_err_t err = i2c_master_bus_add_device(bus->handle, &config, &device);
    if (err == ESP_OK) ++bus->active_unmanaged;
    xiaotai_i2c_bus_esp_unlock(bus);
    if (err != ESP_OK) {
        XIAOTAI_LOGE(I2C_BUS_LOG_TAG, "i2c%d add_device 0x%02x failed: 0x%x",
                     bus->port, (unsigned)address, (unsigned)err);
        return from_esp(err);
    }
    *out_dev = device;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev)
{
    if (!bus || !dev) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(bus);
    if (lock_err != XIAOTAI_OK) return lock_err;
    (void)drain_retired_locked(bus);
    const xiaotai_err_t err = rm_device_locked(bus, (i2c_master_dev_handle_t)dev, true);
    xiaotai_i2c_bus_esp_unlock(bus);
    return err;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms)
{
    if (!bus || !dev || !tx || !tx_size) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(bus);
    if (lock_err != XIAOTAI_OK) return lock_err;
    (void)drain_retired_locked(bus);
    const esp_err_t err = i2c_master_transmit((i2c_master_dev_handle_t)dev, tx, tx_size, timeout_ms);
    xiaotai_i2c_bus_esp_unlock(bus);
    return from_esp(err);
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    if (!bus || !dev || !tx || !tx_size || !rx || !rx_size) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(bus);
    if (lock_err != XIAOTAI_OK) return lock_err;
    (void)drain_retired_locked(bus);
    const esp_err_t err = i2c_master_transmit_receive((i2c_master_dev_handle_t)dev, tx, tx_size, rx, rx_size,
                                                      timeout_ms);
    xiaotai_i2c_bus_esp_unlock(bus);
    return from_esp(err);
}

xiaotai_err_t xiaotai_i2c_bus_esp_release_cached(xiaotai_i2c_bus_t *bus)
{
    if (!bus) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(bus);
    if (lock_err != XIAOTAI_OK) return lock_err;
    xiaotai_err_t first_err = drain_retired_locked(bus);
    for (size_t i = 0; i < I2C_BUS_CACHED_DEVICES_MAX; ++i) {
        if (!bus->cache[i].used) continue;
        const xiaotai_err_t err = rm_device_locked(bus, bus->cache[i].handle, false);
        if (err == XIAOTAI_OK) {
            bus->cache[i] = (i2c_cached_dev_t){0};
        } else if (first_err == XIAOTAI_OK) {
            first_err = err;
        }
    }
    xiaotai_i2c_bus_esp_unlock(bus);
    return first_err;
}

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *bus) { return bus ? bus->port : -1; }

uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { return bus ? bus->hz : 0; }

void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *bus) { return bus ? bus->handle : NULL; }
