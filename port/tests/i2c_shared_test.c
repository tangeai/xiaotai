// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/gpio.h"
#include <assert.h>
#include <stddef.h>

static unsigned calls;
static int respond(uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx, uint32_t m, uint32_t ms)
{
    (void)ms;
    ++calls;
    if (addr == 9) return XIAOTAI_ERR_INVALID_RESPONSE;
    if (addr == 10) return XIAOTAI_ERR_TIMEOUT;
    assert(addr == 8);
    if (m) *rx = n ? *tx : 42;
    return 0;
}

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_I2C);
    assert(cap && cap->major == 1 && cap->minor >= 1 && (cap->features & XIAOTAI_I2C_SHARED));
    assert(cap->ops_size >= sizeof(xiaotai_i2c_shared_ops_t) && cap->limit);
    const xiaotai_i2c_shared_ops_t *ops = cap->ops;
    const xiaotai_gpio_ops_t *gpio = xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    xiaotai_gpio_t *pin = NULL;
    xiaotai_i2c_t *bus = NULL, *peer = NULL, *a = NULL, *b = NULL;
    struct { xiaotai_i2c_config_t cfg; unsigned tail; } ext = {{23, 0, 20, 21, 10000, 1}, 17};
    assert(ops->open_config(&ext.cfg, &bus) == XIAOTAI_ERR_INVALID_SIZE && !bus);
    ext.cfg.struct_size = sizeof(ext);
    assert(!gpio->open(21, XIAOTAI_GPIO_OUTPUT, 0, 0, &pin));
    assert(ops->open_config(&ext.cfg, &bus) == XIAOTAI_ERR_BUSY && !bus);
    assert(!gpio->close(pin));
    assert(!ops->open_config(&ext.cfg, &bus) && ext.tail == 17);
    assert(gpio->open(20, XIAOTAI_GPIO_OUTPUT, 0, 0, &pin) == XIAOTAI_ERR_BUSY);
    assert(!ops->base.open(0, 400000, &peer) && peer != bus);
    a = peer;
    // Invalid physical pins are not conflicts with a live route.
    xiaotai_i2c_config_t bad = ext.cfg;
    bad.sda = UINT32_MAX;
    assert(ops->open_config(&bad, &a) == XIAOTAI_ERR_NOT_FOUND && a == peer);
    bad = ext.cfg;
    bad.scl = 96; // first pin outside the host registry
    assert(ops->open_config(&bad, &a) == XIAOTAI_ERR_NOT_FOUND && a == peer);
    ext.cfg.pullup = 0;
    assert(ops->open_config(&ext.cfg, &a) == XIAOTAI_ERR_BUSY && a == peer);
    ext.cfg.controller = 1;
    assert(ops->open_config(&ext.cfg, &a) == XIAOTAI_ERR_BUSY && a == peer);
    assert(ops->open_device(bus, 8, 9999, &a) == XIAOTAI_ERR_NOT_SUPPORTED && a == peer);
    assert(!ops->open_device(bus, 8, 0, &a));
    assert(!ops->open_device(bus, 8, 0, &b) && a != b && !calls);
    assert(!ops->base.close(a));
    assert(ops->base.close(bus) == XIAOTAI_ERR_BUSY);
    assert(ops->probe(b, 8, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->recover(b, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->release_cached(b) == XIAOTAI_ERR_INVALID_STATE);
    bus_host_i2c(0, respond);
    uint8_t tx = 1, rx = 0;
    assert(ops->base.transfer(b, 9, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(ops->base.transfer(bus, 8, &tx, 1, &rx, UINT32_MAX, 0) == XIAOTAI_ERR_INVALID_SIZE);
    assert(!calls && !ops->recover(peer, 0));
    assert(!ops->probe(bus, 8, 0));
    assert(ops->probe(bus, 9, 0) == XIAOTAI_ERR_NOT_FOUND);
    assert(ops->probe(bus, 10, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(ops->base.transfer(peer, 9, &tx, 1, NULL, 0, 0) == XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!ops->base.transfer(b, 8, &tx, 1, &rx, 1, UINT32_MAX) && rx == 1);
    assert(!ops->release_cached(peer));
    assert(!ops->base.transfer(b, 8, NULL, 0, &rx, 1, 0) && rx == 42);
    assert(!ops->base.close(b) && !ops->base.close(bus));
    assert(gpio->open(20, XIAOTAI_GPIO_OUTPUT, 0, 0, &pin) == XIAOTAI_ERR_BUSY);
    assert(!ops->base.close(peer));
    assert(!gpio->open(20, XIAOTAI_GPIO_OUTPUT, 0, 0, &pin) && !gpio->close(pin));
}
