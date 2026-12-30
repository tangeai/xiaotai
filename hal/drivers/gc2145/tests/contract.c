// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../gc2145.h"
#include "xiaotai/port/os.h"

static struct {
    unsigned calls, fail, second_fail, delays, resets;
    uint8_t page, regs[3][256];
    uint16_t id;
    bool allow_output;
} mock;
static xiaotai_i2c_t *const bus = (xiaotai_i2c_t *)&mock;

void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms == 16 && mock.resets == mock.delays + 1);
    mock.delays++;
}

static xiaotai_err_t transfer(xiaotai_i2c_t *handle, uint32_t addr,
                              const uint8_t *tx, uint32_t n,
                              uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(handle == bus && addr == 0x3c && ms == 37 && tx);
    assert(mock.resets == mock.delays);
    mock.calls++;
    if (rx) {
        assert(n == 1 && len == 1 && mock.page == 0);
        assert(tx[0] == 0xf0 || tx[0] == 0xf1);
        *rx = tx[0] == 0xf0 ? mock.id >> 8 : mock.id & 0xff;
    } else {
        assert(n == 2 && len == 0);
        if (tx[0] == 0xfe) {
            if (tx[1] == 0xf0) {
                mock.resets++;
                mock.page = 0;
            } else {
                assert(tx[1] <= 2);
                mock.page = tx[1];
            }
        } else {
            if (tx[0] == 0xf2)
                assert(!mock.page && (!tx[1] || mock.allow_output));
            mock.regs[mock.page][tx[0]] = tx[1];
        }
    }
    // A timeout need not mean the write was lost.
    if (mock.calls == mock.fail)
        return XIAOTAI_ERR_TIMEOUT;
    return mock.calls == mock.second_fail ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C,
    .major = XIAOTAI_I2C_API_VERSION_MAJOR, .limit = 2,
    .ops = &ops, .ops_size = sizeof(ops)
};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return &cap;
}

static void expect(xiaotai_err_t actual, xiaotai_err_t expected)
{
    assert(actual == expected);
}

static void prepare(uint16_t id)
{
    memset(&mock, 0, sizeof(mock));
    mock.id = id;
    mock.page = 2;
    mock.regs[0][0xf2] = 0xff;
}

int main(void)
{
    gc2145_t dev = {0};
    const gc2145_driver_t *driver = &gc2145_driver;
    assert(strcmp(driver->model, "GC2145") == 0);
    expect(driver->open(NULL, query, bus, 37), XIAOTAI_ERR_INVALID_ARG);
    expect(driver->open(&dev, NULL, bus, 37), XIAOTAI_ERR_INVALID_ARG);
    expect(driver->open(&dev, query, NULL, 37), XIAOTAI_ERR_INVALID_ARG);
    expect(gc2145_set_stream(NULL, true, 37), XIAOTAI_ERR_INVALID_ARG);
    expect(gc2145_close(NULL, 37), XIAOTAI_ERR_INVALID_ARG);
    expect(gc2145_set_stream(&dev, true, 37), XIAOTAI_ERR_INVALID_STATE);
    cap.limit = 1;
    expect(driver->open(&dev, query, bus, 37), XIAOTAI_ERR_NOT_SUPPORTED);
    cap.limit = 2;
    assert(!mock.calls);

    prepare(0x2144);
    expect(driver->open(&dev, query, bus, 37), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(mock.calls == 3 && !mock.resets && !dev.bus);
    prepare(0x2045);
    expect(driver->open(&dev, query, bus, 37), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(mock.calls == 3 && !mock.resets && !dev.bus);

    prepare(0x2145);
    expect(driver->open(&dev, query, bus, 37), XIAOTAI_OK);
    unsigned count = mock.calls;
    assert(mock.delays == 1 && mock.page == 0 && dev.state == GC2145_STANDBY);
    const uint8_t *p = mock.regs[0];
    assert(p[0xf2] == 0 && p[0x84] == 6 && p[0x90] == 1);
    assert(p[0x95] == 1 && p[0x96] == 0xe0 && p[0x97] == 2 && p[0x98] == 0x80);
    assert(mock.regs[1][0x21] == 0x14 && mock.regs[2][0x46] == 0xcf);
    expect(driver->open(&dev, query, bus, 37), XIAOTAI_ERR_INVALID_STATE);
    expect(gc2145_set_stream(&dev, false, 37), XIAOTAI_OK);
    assert(mock.calls == count);
    mock.allow_output = true;
    expect(gc2145_set_stream(&dev, true, 37), XIAOTAI_OK);
    expect(gc2145_set_stream(&dev, true, 37), XIAOTAI_OK);
    assert(mock.calls == count + 2 && p[0xf2] == 15 && dev.state == GC2145_RUNNING);
    expect(gc2145_set_stream(&dev, false, 37), XIAOTAI_OK);
    assert(p[0xf2] == 0 && dev.state == GC2145_STANDBY);
    mock.fail = mock.calls + 2;
    expect(gc2145_set_stream(&dev, true, 37), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == GC2145_RECOVER);
    expect(gc2145_set_stream(&dev, true, 37), XIAOTAI_ERR_INVALID_STATE);
    mock.fail = mock.calls + 1;
    expect(gc2145_close(&dev, 37), XIAOTAI_ERR_TIMEOUT);
    assert(dev.bus == bus);
    expect(gc2145_close(&dev, 37), XIAOTAI_OK);
    assert(!dev.bus && !p[0xf2]);
    unsigned closed = mock.calls;
    expect(gc2145_close(&dev, 37), XIAOTAI_OK);
    assert(mock.calls == closed);

    for (unsigned i = 1; i <= count; ++i) {
        prepare(0x2145);
        mock.fail = i;
        expect(driver->open(&dev, query, bus, 37), XIAOTAI_ERR_TIMEOUT);
        assert(dev.state == GC2145_CLOSED && !dev.bus && !dev.ops);
        if (i <= 3)
            assert(mock.calls == i && !mock.resets);
        else
            assert(mock.calls == i + 2 && !mock.page && !p[0xf2]);
    }

    prepare(0x2145);
    mock.fail = count / 2;
    mock.second_fail = mock.fail + 1;
    expect(driver->open(&dev, query, bus, 37), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == GC2145_RECOVER && dev.bus == bus);
    expect(driver->open(&dev, query, bus, 37), XIAOTAI_ERR_INVALID_STATE);
    expect(gc2145_close(&dev, 37), XIAOTAI_OK);
    assert(!dev.bus && !mock.page && !p[0xf2]);
    return 0;
}
