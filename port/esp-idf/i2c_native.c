// SPDX-License-Identifier: MIT
#include "i2c_internal.h"
#include "bus_idf.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include <limits.h>

static i2c_master_bus_handle_t wires[BUS_PORTS];
static xiaotai_i2c_config_t routes[BUS_PORTS];

bool i2c_valid_pin(uint32_t pin)
{
    return pin < 64 && GPIO_IS_VALID_OUTPUT_GPIO((int)pin);
}

int bus_route_i2c(uint32_t p, int sda, int scl, bus_i2c_topology topology)
{
    // IDF can pulse SCL on timeout. Only accept single-master board routes.
    if (bus_check_topology(topology)) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (p >= BUS_PORTS || p >= SOC_I2C_NUM || sda == scl ||
        !i2c_valid_pin(sda) || !i2c_valid_pin(scl))
        return XIAOTAI_ERR_INVALID_ARG;
    if (routes[p].struct_size || wires[p]) return XIAOTAI_ERR_BUSY;
    routes[p] = (xiaotai_i2c_config_t){sizeof(routes[p]), p, sda, scl, 0, 1};
    return 0;
}

int i2c_default_route(uint32_t p, xiaotai_i2c_config_t *r)
{
    if (p >= SOC_I2C_NUM) return XIAOTAI_ERR_NOT_FOUND;
    if (!routes[p].struct_size) return XIAOTAI_ERR_NOT_SUPPORTED;
    r->sda = routes[p].sda;
    r->scl = routes[p].scl;
    return 0;
}

static int hardware(int err)
{
    if (!err || err == ESP_ERR_NO_MEM || err == ESP_ERR_TIMEOUT) return err;
    return XIAOTAI_FAIL;
}

int i2c_start(const xiaotai_i2c_config_t *r)
{
    uint32_t p = r->controller;
    if (p >= SOC_I2C_NUM) return XIAOTAI_ERR_NOT_FOUND;
    if (routes[p].struct_size &&
        (routes[p].sda != r->sda || routes[p].scl != r->scl || routes[p].pullup != r->pullup))
        return XIAOTAI_ERR_BUSY;
    const i2c_master_bus_config_t cfg = {
        .i2c_port = p, .sda_io_num = r->sda, .scl_io_num = r->scl,
        .clk_source = I2C_CLK_SRC_DEFAULT, .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = r->pullup,
    };
    i2c_master_bus_handle_t handle = NULL;
    int err = i2c_new_master_bus(&cfg, &handle);
    if (!err) wires[p] = handle;
    if (err == ESP_ERR_INVALID_STATE || err == ESP_ERR_NOT_FOUND) return XIAOTAI_ERR_BUSY;
    return hardware(err);
}

int i2c_stop(uint32_t p)
{
    int err = i2c_del_master_bus(wires[p]);
    if (!err) wires[p] = NULL;
    return hardware(err);
}

int i2c_attach(uint32_t p, bus_i2c_device *d)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = d->address,
        .scl_speed_hz = d->hz >= 400000 ? 400000 : d->hz >= 100000 ? 100000 : 10000,
    };
    i2c_master_dev_handle_t dev = NULL;
    int err = i2c_master_bus_add_device(wires[p], &cfg, &dev);
    if (!err) d->native = dev;
    return hardware(err);
}

int i2c_detach(bus_i2c_device *d) { return hardware(i2c_master_bus_rm_device(d->native)); }

static int timeout(uint32_t ms)
{
    return ms == UINT32_MAX ? -1 : ms > INT_MAX ? INT_MAX : (int)ms;
}

int i2c_wire(uint32_t p, const bus_i2c_device *d, const uint8_t *tx, uint32_t n,
             uint8_t *rx, uint32_t m, uint32_t ms)
{
    (void)p;
    int err;
    if (n && m) err = i2c_master_transmit_receive(d->native, tx, n, rx, m, timeout(ms));
    else if (m) err = i2c_master_receive(d->native, rx, m, timeout(ms));
    else err = i2c_master_transmit(d->native, tx, n, timeout(ms));
    if (err == ESP_ERR_INVALID_RESPONSE || err == ESP_ERR_NOT_FOUND) return XIAOTAI_ERR_INVALID_RESPONSE;
    return hardware(err);
}

int i2c_ping(uint32_t p, uint32_t addr, uint32_t hz, uint32_t ms)
{
    // IDF always programs standard mode for the address-only operation.
    if (hz < 100000) return XIAOTAI_ERR_NOT_SUPPORTED;
    int err = i2c_master_probe(wires[p], addr, timeout(ms));
    if (err == ESP_ERR_NOT_FOUND || err == ESP_ERR_INVALID_RESPONSE) return XIAOTAI_ERR_NOT_FOUND;
    return hardware(err);
}

bool i2c_idle(const xiaotai_i2c_config_t *r)
{
    return gpio_get_level(r->sda) && gpio_get_level(r->scl);
}

int i2c_reset(uint32_t p) { return hardware(i2c_master_bus_reset(wires[p])); }

xiaotai_err_t bus_i2c_probe(xiaotai_i2c_t *d, uint32_t address, uint32_t timeout_ms)
{
    return bus_i2c_shared.probe(d, address, timeout_ms);
}

xiaotai_err_t bus_i2c_probe_first(xiaotai_i2c_t *d, const uint8_t *addresses, size_t count,
                                  uint32_t timeout_ms, uint8_t *found_out)
{
    if (!d || !addresses || !count || !found_out)
        return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0; i < count; ++i) {
        if (addresses[i] < 8u || addresses[i] > 119u)
            return XIAOTAI_ERR_INVALID_ARG;
    }
    bus_budget b = budget_start(timeout_ms);
    for (size_t i = 0; i < count; ++i) {
        uint32_t left = remaining(b);
        if (b.ms && !left)
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_err_t err = bus_i2c_probe(d, addresses[i], left);
        if (err == XIAOTAI_OK) {
            *found_out = addresses[i];
            return XIAOTAI_OK;
        }
        if (err != XIAOTAI_ERR_NOT_FOUND)
            return err;
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

#ifdef BUS_CSI_QUEUE
#include "csi_internal.h"

// The CSI queue owns the binding across streams. Its initial successful
// prepare pins this controller. All SCCB operations take the transfer lock.
int csi_bus_lock(uint32_t port, void **native)
{
    if (port >= SOC_I2C_NUM) return XIAOTAI_ERR_NOT_FOUND;
    int err = i2c_csi_begin(port);
    if (!err) *native = wires[port];
    return err;
}

void csi_bus_unlock(uint32_t port, bool bind)
{
    i2c_csi_end(port, bind);
}
#endif

#ifdef BUS_DVP_CAPTURE
#include "dvp_internal.h"
bool dvp_controller_exists(uint32_t port) { return port < BUS_PORTS && port < SOC_I2C_NUM; }
#endif
