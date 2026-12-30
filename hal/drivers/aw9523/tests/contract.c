// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../aw9523.h"

struct xiaotai_i2c { uint8_t reg[256]; };
static struct xiaotai_i2c bus;
static aw9523_t dev;
static aw9523_config_t cfg = {0x58, 0xf3e7, 0x8205, true};
static unsigned calls, fail_at, nack_at;
static uint8_t data[32];
static uint8_t trace[32];

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == cfg.address && ms == 17 && tx);
    assert(n == (rx ? 1u : 2u) && len == (rx ? 1u : 0u));
    assert(calls < sizeof(trace));
    data[calls] = rx ? 0 : tx[1];
    trace[calls++] = tx[0] | (rx ? 0 : 0x80);
    if (calls == nack_at) return XIAOTAI_ERR_INVALID_RESPONSE;
    int nested = aw9523_close(&dev);
    assert(nested == XIAOTAI_ERR_BUSY);
    if (rx) *rx = b->reg[tx[0]];
    else b->reg[tx[0]] = tx[1]; // timeout can follow a latched write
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
    return aw9523_driver.open(&dev, query, &bus, &cfg, 17);
}

static void invalid(void)
{
    int e = aw9523_driver.open(NULL, query, &bus, &cfg, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_driver.open(&dev, NULL, &bus, &cfg, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_driver.open(&dev, query, NULL, &cfg, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_driver.open(&dev, query, &bus, NULL, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    aw9523_config_t saved = cfg;
    cfg.levels |= 8;
    assert(start() == XIAOTAI_ERR_INVALID_ARG && !calls);
    cfg = saved;
    cfg.address = 0x57;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    cfg.address = 0x5c;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    cfg = saved;
    cfg.outputs = 65536;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    cfg = saved;
    cfg.levels = 65536;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    cfg = saved;
    cap.limit = 1;
    e = start();
    assert(e == XIAOTAI_ERR_NOT_SUPPORTED && !calls);
    cap.limit = 2;
    e = start();
    assert(e == XIAOTAI_ERR_INVALID_RESPONSE && calls == 1);
    e = aw9523_close(NULL);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
}

static void transitions(void)
{
    aw9523_config_t saved = cfg;
    bus.reg[0x10] = 0x23;
    for (cfg.address = 0x59; cfg.address <= 0x5b; ++cfg.address) {
        bus.reg[4] = bus.reg[5] = 0;
        assert(!start());
        assert(trace[8] == 0x84 && data[8] == 0x18);
        assert(trace[9] == 0x85 && data[9] == 0x0c);
        assert(!aw9523_close(&dev));
    }
    cfg = (aw9523_config_t){0x5b, 0x0309, 9, false};
    struct xiaotai_i2c before = bus;
    const uint8_t writes[] = {0x84, 0x85, 0x91, 0x82, 0x83, 0x84, 0x85, 0x92, 0x93};
    for (fail_at = 9; fail_at <= 17; ++fail_at) {
        assert(start() == XIAOTAI_ERR_TIMEOUT);
        assert(!memcmp(&bus, &before, sizeof(bus)));
        assert(!memcmp(trace + 8, writes, fail_at - 8));
        for (unsigned i = 8; i < fail_at; ++i)
            assert(trace[2 * fail_at - 1 - i] == writes[i - 8]);
        if (fail_at >= 14) assert(data[2 * fail_at - 14] == 0xfe);
        if (fail_at >= 15) assert(data[2 * fail_at - 15] == 0xfc);
    }
    fail_at = 15;
    nack_at = 16;
    assert(start() == XIAOTAI_ERR_TIMEOUT && !dev.bus);
    assert(calls == 16);
    fail_at = nack_at = 0;
    bus = before;
    assert(!start() && !memcmp(trace + 8, writes, sizeof(writes)));
    assert(data[8] == 0xfe && data[9] == 0xfc && !(data[10] & 0x10));
    assert(!aw9523_close(&dev));
    cfg = saved;
}

int main(void)
{
    assert(!strcmp(aw9523_driver.model, "AW9523"));
    invalid();
    transitions();
    memset(bus.reg, 0x32, sizeof(bus.reg));
    bus.reg[4] = bus.reg[5] = 0xff;
    bus.reg[0x10] = 0x23;
    bus.reg[0x11] = 0x02;
    struct xiaotai_i2c before = bus;
    const uint8_t expected[] = {
        0x10, 2, 3, 0x11, 4, 5, 0x12, 0x13,
        0x82, 0x83, 0x91, 0x84, 0x85, 0x92, 0x93
    };
    for (fail_at = 1; fail_at <= sizeof(expected); ++fail_at) {
        int e = start();
        assert(e == XIAOTAI_ERR_TIMEOUT && !dev.bus && !dev.ops);
        if (fail_at >= 12) {
            assert(trace[2 * fail_at - 12] == 0x84 && data[2 * fail_at - 12] == 0xff);
            assert(trace[2 * fail_at - 11] == 0x91 && data[2 * fail_at - 11] == 2);
            assert(trace[2 * fail_at - 9] == 0x82);
        }
        assert(!memcmp(bus.reg, before.reg, sizeof(bus.reg)));
        e = aw9523_write(&dev, 0, 1, 0, 17);
        assert(e == XIAOTAI_ERR_INVALID_STATE);
    }
    fail_at = 0;
    int e = start();
    assert(!e && calls == sizeof(expected) && !memcmp(expected, trace, calls));
    assert(bus.reg[2] == 5 && bus.reg[3] == 0x82 && bus.reg[0x11] == 0x12);
    assert(bus.reg[4] == 0x18 && bus.reg[5] == 0x0c);
    assert(bus.reg[0x12] == 255 && bus.reg[0x13] == 255);
    e = start();
    assert(e == XIAOTAI_ERR_BUSY);
    uint8_t pins = 9;
    e = aw9523_read(NULL, 0, &pins, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_read(&dev, 0, NULL, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_read(&dev, 2, &pins, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_write(NULL, 0, 1, 0, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_write(&dev, 2, 1, 0, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_write(&dev, 1, 0, 0, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_write(&dev, 1, 256, 0, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = aw9523_write(&dev, 1, 1, 2, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG && !calls);
    fail_at = 1;
    e = aw9523_read(&dev, 1, &pins, 17);
    assert(e == XIAOTAI_ERR_TIMEOUT && pins == 9);
    bus.reg[1] = 0x87;
    e = aw9523_read(&dev, 1, &pins, 17);
    assert(!e && pins == 0x87);
    fail_at = calls + 1;
    e = aw9523_write(&dev, 1, 2, 0, 17);
    assert(e == XIAOTAI_ERR_TIMEOUT && bus.reg[3] == 0x82);
    fail_at = calls + 2;
    e = aw9523_write(&dev, 1, 2, 0, 17);
    assert(e == XIAOTAI_ERR_TIMEOUT);
    e = aw9523_write(&dev, 1, 1, 1, 17);
    assert(!e && bus.reg[3] == 0x81 && bus.reg[2] == 5);
    e = aw9523_close(&dev);
    assert(!e);
    e = aw9523_close(&dev);
    assert(!e);
    cfg = (aw9523_config_t){0x5b, 65535, 65535, false};
    fail_at = 0;
    e = start();
    assert(!e && bus.reg[0x11] == 0x02 && bus.reg[4] == 0 && bus.reg[5] == 0);
    e = aw9523_write(&dev, 0, 255, 0, 17);
    assert(!e && !bus.reg[2] && bus.reg[3] == 255);
    e = aw9523_close(&dev);
    assert(!e);
    return 0;
}
