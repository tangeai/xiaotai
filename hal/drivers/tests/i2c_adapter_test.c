// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "i2c_bus_esp.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/mem.h"
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>

#include "output_query.h"
static xiaotai_chip_cap_t discovery, cap;
static xiaotai_i2c_shared_ops_t ops;
static xiaotai_i2c_t *opened;
static int wire_error;

static const xiaotai_chip_cap_t *fake_query(uint32_t id)
{
    if (id == XIAOTAI_CHIP_DISCOVERY) return &discovery;
    return id == XIAOTAI_CHIP_I2C ? &cap : NULL;
}

const xiaotai_chip_query_t xiaotai_output_query = fake_query;

static int record_config(const xiaotai_i2c_config_t *c, xiaotai_i2c_t **out)
{
    assert(c->struct_size == 24 && c->controller == 1 && c->sda == 7 && c->scl == 8);
    assert(c->pullup && c->hz == 400000);
    const xiaotai_i2c_shared_ops_t *real = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    int err = real->open_config(c, out);
    if (!err) opened = *out;
    return err;
}

static int wire(uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx, uint32_t m, uint32_t ms)
{
    assert(addr == 0x38);
    if (m) {
        assert(ms == UINT32_MAX && n == 1 && m == 1);
        *rx = *tx;
    } else assert(ms <= 20);
    return wire_error;
}

int main(void)
{
    discovery = *xiaotai_chip_query(XIAOTAI_CHIP_DISCOVERY);
    cap = *xiaotai_chip_query(XIAOTAI_CHIP_I2C);
    ops = *(const xiaotai_i2c_shared_ops_t *)cap.ops;
    cap.ops = &ops;
    ops.open_config = record_config;
    const xiaotai_i2c_bus_config_t r = {1, 7, 8, 400000, true};
    xiaotai_i2c_bus_t *b = (void *)&discovery;
#define REJECT(field, value, expected) do { \
    const xiaotai_chip_cap_t saved = cap, saved_api = discovery; \
    const xiaotai_i2c_shared_ops_t saved_ops = ops; \
    field = value; \
    int rc = xiaotai_i2c_bus_open(&r, &b); \
    assert(rc == (expected) && b == (void *)&discovery && !opened); \
    cap = saved; discovery = saved_api; ops = saved_ops; \
} while (0)
    REJECT(discovery.struct_size, 4, XIAOTAI_ERR_INVALID_SIZE);
    REJECT(discovery.major, 2, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(cap.struct_size, 4, XIAOTAI_ERR_INVALID_SIZE);
    REJECT(cap.id, XIAOTAI_CHIP_SPI, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(cap.major, 2, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(cap.minor, 0, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(cap.features, 0, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(cap.limit, 0, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(cap.ops_size, sizeof(ops) - 1, XIAOTAI_ERR_INVALID_SIZE);
    REJECT(cap.ops, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(ops.base.open, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(ops.base.close, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(ops.base.transfer, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(ops.open_config, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(ops.open_device, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(ops.release_cached, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(ops.probe, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
    REJECT(ops.recover, NULL, XIAOTAI_ERR_NOT_SUPPORTED);
#undef REJECT
    int rc = xiaotai_i2c_bus_open(&r, &b);
    assert(!rc && opened);
    bus_host_i2c(1, wire);
    uint8_t tx = 12, rx = 0;
    wire_error = XIAOTAI_ERR_INVALID_RESPONSE;
    rc = xiaotai_i2c_bus_write(b, 0x38, &tx, 1);
    assert(rc == XIAOTAI_ERR_NOT_FOUND);
    wire_error = XIAOTAI_FAIL;
    rc = xiaotai_i2c_bus_write(b, 0x38, &tx, 1);
    assert(rc == XIAOTAI_FAIL);
    wire_error = XIAOTAI_ERR_TIMEOUT;
    rc = xiaotai_i2c_bus_probe(b, 0x38);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    wire_error = 0;
    void *dev = b;
    rc = xiaotai_i2c_bus_esp_add_device(b, 0x38, 1, &dev);
    assert(rc == XIAOTAI_ERR_NOT_SUPPORTED && dev == b);
    rc = xiaotai_i2c_bus_esp_add_device(b, 0x38, 100000, &dev);
    assert(!rc);
    rc = xiaotai_i2c_bus_esp_transmit_receive(b, dev, &tx, 1, &rx, 1, -1);
    assert(!rc && rx == tx);
    rc = xiaotai_i2c_bus_esp_release_cached(b);
    assert(!rc);
    rc = ops.base.close(opened);
    assert(rc == XIAOTAI_ERR_BUSY);
    rc = xiaotai_i2c_bus_esp_rm_device(b, dev);
    assert(!rc);
    rc = ops.base.close(opened);
    assert(!rc);
    xiaotai_mem_free(b);
}
