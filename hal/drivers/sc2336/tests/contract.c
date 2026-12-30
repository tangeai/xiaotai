// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../sc2336.h"

struct xiaotai_i2c { unsigned calls, fail; uint8_t low; };
static struct xiaotai_i2c bus;
static unsigned trace[16];

static xiaotai_err_t transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                              uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == 0x30 && tx && b->calls < 16);
    if (rx) {
        assert(n == 2 && len == 1 && ms == 0 && tx[0] == 0x31);
        assert(tx[1] == 7 || tx[1] == 8);
        trace[b->calls++] = 0x3100u + tx[1];
        *rx = tx[1] == 7 ? 0xcb : b->low;
    } else {
        assert(n == 3 && !len && tx[0] == 1 && !tx[1] && tx[2] <= 1);
        assert(ms == (tx[2] ? UINT32_MAX : 0));
        trace[b->calls++] = tx[2];
    }
    return b->calls == b->fail ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 3, .ops_size = sizeof(ops), .ops = &ops
};
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return &cap;
}

int main(void)
{
    sc2336_t d = {0};
    const sc2336_driver_t *driver = &sc2336_driver;
    assert(strcmp(driver->model, "SC2336") == 0);
    int e = driver->open(NULL, query, &bus, 0);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = driver->open(&d, NULL, &bus, 0);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = driver->open(&d, query, NULL, 0);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = sc2336_close(NULL, 0);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = sc2336_set_stream(NULL, true, 0);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    cap.limit = 2;
    e = driver->open(&d, query, &bus, 0);
    assert(e == XIAOTAI_ERR_NOT_SUPPORTED && !bus.calls);
    cap.limit = 3;
    e = driver->open(&d, query, &bus, 0);
    assert(e == XIAOTAI_ERR_INVALID_RESPONSE && bus.calls == 2 && !d.bus);

    for (unsigned i = 1; i <= 3; ++i) {
        bus = (struct xiaotai_i2c){.low = 0x3a, .fail = i};
        e = driver->open(&d, query, &bus, 0);
        assert(e == XIAOTAI_ERR_TIMEOUT && bus.calls == i);
        e = sc2336_set_stream(&d, true, UINT32_MAX);
        assert(e == XIAOTAI_ERR_INVALID_STATE);
        e = sc2336_close(&d, 0);
        assert(!e && !d.bus && bus.calls == (i == 3 ? 4 : i));
    }
    bus = (struct xiaotai_i2c){.low = 0x3a};
    e = driver->open(&d, query, &bus, 0);
    assert(!e && bus.calls == 3 && trace[0] == 0x3107 && trace[1] == 0x3108 && !trace[2]);
    e = driver->open(&d, query, &bus, 0);
    assert(e == XIAOTAI_ERR_INVALID_STATE);
    e = sc2336_set_stream(&d, true, UINT32_MAX);
    assert(!e && trace[3] == 1 && d.state == SC2336_RUNNING);
    e = sc2336_set_stream(&d, false, 0);
    assert(!e && !trace[4] && d.state == SC2336_STANDBY);
    bus.fail = 6;
    e = sc2336_set_stream(&d, true, UINT32_MAX);
    assert(e == XIAOTAI_ERR_TIMEOUT && d.state == SC2336_RECOVER);
    bus.fail = 7;
    e = sc2336_close(&d, 0);
    assert(e == XIAOTAI_ERR_TIMEOUT && d.bus == &bus);
    e = sc2336_close(&d, 0);
    assert(!e && !d.bus && !trace[7]);
    e = sc2336_close(&d, 0);
    assert(!e && bus.calls == 8);
    return 0;
}
