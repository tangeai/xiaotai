// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../tca9554.h"

struct xiaotai_i2c { uint8_t reg[4]; };
static struct xiaotai_i2c bus;
static tca9554_t dev;
static tca9554_config_t cfg = {0x20, 0x4f, 0x30, 0x04};
static unsigned calls, fail_at;
static uint8_t trace[32];
static bool hot;

static int transfer(xiaotai_i2c_t *b, uint32_t address, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && address == cfg.address && ms == 17);
    assert(tx && tx[0] < 4 && n == (rx ? 1u : 2u) && len == (rx ? 1u : 0u));
    assert(calls < sizeof(trace));
    trace[calls++] = tx[0] | (rx ? 0 : 0x80);
    int nested = tca9554_close(&dev);
    assert(nested == XIAOTAI_ERR_BUSY);
    if (rx) *rx = b->reg[tx[0]];
    else b->reg[tx[0]] = tx[1]; // Timeout after the latch changed.
    if (hot && !rx) {
        uint8_t driven = (uint8_t)~b->reg[TCA9554_CONFIG];
        uint8_t latch = b->reg[TCA9554_OUTPUT];
        // P0 leaves output high; P4/P5/P7 must only drive their new levels.
        assert(!(driven & 0x01 & (latch ^ 0x55)));
        assert(!(driven & 0xb0 & (latch ^ cfg.levels)));
    }
    return calls == fail_at ? XIAOTAI_ERR_TIMEOUT : 0;
}

static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 2, .ops_size = sizeof(ops), .ops = &ops
};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    return id == XIAOTAI_CHIP_I2C ? &cap : NULL;
}

static int start(void)
{
    calls = 0;
    return tca9554_driver.open(&dev, query, &bus, &cfg, 17);
}

static void invalid(void)
{
    int e = tca9554_driver.open(NULL, query, &bus, &cfg, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = tca9554_driver.open(&dev, NULL, &bus, &cfg, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = tca9554_driver.open(&dev, query, NULL, &cfg, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = tca9554_driver.open(&dev, query, &bus, NULL, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    cap.limit = 1;
    e = start();
    assert(e == XIAOTAI_ERR_NOT_SUPPORTED && !calls);
    cap.limit = 2;
    const uint32_t bad[] = {0, 0x1f, 0x28, 0x37, 0x40, 0x120};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        cfg.address = bad[i];
        e = start();
        assert(e == XIAOTAI_ERR_INVALID_ARG && !calls);
    }
    cfg.address = 0x20;
    e = tca9554_close(NULL);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = tca9554_read(&dev, TCA9554_INPUT, NULL, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = tca9554_write(NULL, TCA9554_OUTPUT, 0, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = tca9554_write_pin(&dev, 8, true, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = tca9554_write_pin(&dev, UINT32_MAX, false, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = tca9554_write(&dev, TCA9554_INPUT, 0, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    uint8_t value;
    e = tca9554_read(&dev, (tca9554_reg_t)4, &value, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG && !calls);
}

static void rollback(void)
{
    const uint8_t old[] = {0x42, 0x55, 0x80, 0xfe};
    memcpy(bus.reg, old, sizeof(old));
    const uint8_t forward[] = {1, 2, 3, 0x83, 0x81, 0x82, 0x83};
    const uint8_t restore[][4] = {
        {0x83}, {0x81, 0x83}, {0x81, 0x82, 0x83}, {0x83, 0x81, 0x82, 0x83}
    };
    hot = true;
    for (fail_at = 1; fail_at <= sizeof(forward); ++fail_at) {
        int e = start();
        assert(e == XIAOTAI_ERR_TIMEOUT && !dev.bus && !dev.output_valid);
        assert(calls == fail_at + (fail_at > 3 ? fail_at - 3 : 0));
        assert(!memcmp(trace, forward, fail_at));
        if (fail_at > 3)
            assert(!memcmp(trace + fail_at, restore[fail_at - 4], calls - fail_at));
        int diff = memcmp(bus.reg, old, sizeof(old));
        assert(!diff);
        e = tca9554_write_pin(&dev, 1, true, 17);
        assert(e == XIAOTAI_ERR_INVALID_STATE);
    }
    fail_at = 0;
    int e = start();
    assert(!e && calls == sizeof(forward) && !memcmp(trace, forward, calls));
    assert(bus.reg[1] == cfg.levels && bus.reg[2] == cfg.polarity && bus.reg[3] == cfg.inputs);
    e = tca9554_close(&dev);
    assert(!e);
    hot = false;
}

static void exercise(void)
{
    bus.reg[TCA9554_CONFIG] = 0xff;
    int e = start();
    assert(!e && calls == 6);
    const uint8_t expected[] = {1, 2, 3, 0x81, 0x82, 0x83};
    int diff = memcmp(trace, expected, sizeof(expected));
    assert(!diff && bus.reg[1] == 0x30 && bus.reg[2] == 4 && bus.reg[3] == 0x4f);
    e = start();
    assert(e == XIAOTAI_ERR_BUSY && !calls);
    bus.reg[0] = 0xa5;
    uint8_t v = 0;
    e = tca9554_read(&dev, TCA9554_INPUT, &v, 17);
    assert(!e && v == 0xa5);
    for (unsigned i = 1; i <= 3; ++i) {
        e = tca9554_write(&dev, (tca9554_reg_t)i, 0x10 + i, 17);
        assert(!e && bus.reg[i] == 0x10 + i);
        e = tca9554_read(&dev, (tca9554_reg_t)i, &v, 17);
        assert(!e && v == 0x10 + i);
    }
    unsigned before = calls;
    e = tca9554_write_pin(&dev, 7, true, 17);
    assert(!e && bus.reg[1] == 0x91 && calls == before + 1);
    fail_at = calls + 1;
    e = tca9554_write_pin(&dev, 0, false, 17);
    assert(e == XIAOTAI_ERR_TIMEOUT && dev.output == 0x91 && !dev.output_valid);
    fail_at = calls + 1;
    e = tca9554_write_pin(&dev, 4, false, 17);
    assert(e == XIAOTAI_ERR_TIMEOUT && bus.reg[1] == 0x90 && !dev.output_valid);
    e = tca9554_write_pin(&dev, 4, false, 17);
    assert(!e && bus.reg[1] == 0x80 && dev.output_valid && dev.output == 0x80);
    fail_at = calls + 1;
    e = tca9554_read(&dev, TCA9554_INPUT, &v, 17);
    assert(e == XIAOTAI_ERR_TIMEOUT && v == 0x13);
    fail_at = 0;
    e = tca9554_close(&dev);
    assert(!e && !dev.bus && !dev.output_valid);
    e = tca9554_close(&dev);
    assert(!e);
    e = tca9554_read(&dev, TCA9554_INPUT, &v, 17);
    assert(e == XIAOTAI_ERR_INVALID_STATE);
}

int main(void)
{
    invalid();
    rollback();
    const uint8_t addresses[] = {0x20, 0x27, 0x38, 0x3f};
    for (size_t i = 0; i < sizeof(addresses); ++i) {
        cfg.address = addresses[i];
        exercise();
    }
    return 0;
}
