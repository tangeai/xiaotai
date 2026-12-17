// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/i2c_bus.h on the I2C master driver. */
#include "xiaotai/drivers/i2c_bus.h"

#include "driver/i2c_master.h"
#include "xiaotai/port/mem.h"

#define PROBE_TIMEOUT_MS 20

struct xiaotai_i2c_bus {
    i2c_master_bus_handle_t handle;
    uint32_t hz;
    int port;
};

xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *config, xiaotai_i2c_bus_t **out)
{
    if (!config || !out || config->sda_pin < 0 || config->scl_pin < 0 || !config->hz) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_i2c_bus_t *bus = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*bus));
    if (!bus) return XIAOTAI_ERR_NO_MEM;
    const i2c_master_bus_config_t native = {
        .i2c_port = config->port, .sda_io_num = config->sda_pin, .scl_io_num = config->scl_pin,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = config->pullup,
    };
    const esp_err_t err = i2c_new_master_bus(&native, &bus->handle);
    if (err != ESP_OK) {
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
    const esp_err_t err = i2c_master_probe(bus->handle, address, PROBE_TIMEOUT_MS);
    return err == ESP_OK ? XIAOTAI_OK : err == ESP_ERR_TIMEOUT ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_NOT_FOUND;
}

xiaotai_err_t xiaotai_i2c_bus_write(xiaotai_i2c_bus_t *bus, uint8_t address, const uint8_t *data, size_t size)
{
    if (!bus || address > 0x7f || !data || !size) return XIAOTAI_ERR_INVALID_ARG;
    const i2c_device_config_t config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = bus->hz,
    };
    i2c_master_dev_handle_t device;
    esp_err_t err = i2c_master_bus_add_device(bus->handle, &config, &device);
    if (err != ESP_OK) return err == ESP_ERR_NO_MEM ? XIAOTAI_ERR_NO_MEM : XIAOTAI_FAIL;
    err = i2c_master_transmit(device, data, size, PROBE_TIMEOUT_MS);
    (void)i2c_master_bus_rm_device(device);
    return err == ESP_OK ? XIAOTAI_OK : err == ESP_ERR_TIMEOUT ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_ERR_NOT_FOUND;
}

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *bus) { return bus ? bus->port : -1; }

uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { return bus ? bus->hz : 0; }

void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *bus) { return bus ? bus->handle : NULL; }
