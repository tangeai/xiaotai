// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <string.h>
#include "../cst820.h"

struct xiaotai_i2c { int unused; };
static xiaotai_i2c_t bus;
static cst820_t dev;
static cst820_config_t cfg = {.address = 0x15, .width = 360, .height = 448};
static uint8_t chip = 0xb7, report[5];
static unsigned calls, resets;
static int fault = -1;
static bool absent, nack, reset_ready;

static int reset(void *ctx, uint32_t ms)
{
    assert(ctx == &bus && ms == 17);
    ++resets;
    reset_ready = fault != 256;
    return fault == 256 ? XIAOTAI_FAIL : 0;
}

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == 0x15 && tx && ms == 17);
    ++calls;
    switch (tx[0]) {
    case 0xa7:
        assert(!cfg.reset || reset_ready);
        reset_ready = false;
        assert(n == 1 && len == 1 && rx);
        *rx = chip;
        break;
    case 2:
        assert(n == 1 && len == 5 && rx);
        if (nack) return XIAOTAI_ERR_INVALID_RESPONSE;
        memcpy(rx, report, len);
        break;
    case 0xfe:
        assert(n == 2 && !rx && !len && tx[1] == !cfg.auto_sleep);
        break;
    case 0xa5:
        assert(n == 2 && !rx && !len && tx[1] == 3);
        break;
    default:
        assert(0);
    }
    return fault == tx[0] ? XIAOTAI_ERR_TIMEOUT : 0;
}

static int unused_open(uint32_t id, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)id;
    (void)hz;
    (void)out;
    assert(0);
    return XIAOTAI_FAIL;
}
static int unused_close(xiaotai_i2c_t *b)
{
    (void)b;
    assert(0);
    return XIAOTAI_FAIL;
}
static xiaotai_i2c_ops_t ops = {unused_open, transfer, unused_close};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof cap, .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 6, .ops_size = sizeof ops, .ops = &ops
};
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return absent ? NULL : &cap;
}

// Evaluate the call even in builds which disable assertions.
#define EXPECT(call, expected) do { int result_ = (call); assert(result_ == (expected)); } while (0)
#define OPEN() cst820_driver.open(&dev, query, &bus, &cfg, 17)

static void unsupported(void)
{
    EXPECT(OPEN(), XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!calls && dev.state == CST820_CLOSED);
}

static void capabilities(void)
{
    const xiaotai_chip_cap_t good = cap;
    absent = true;
    unsupported();
    absent = false;
    --cap.struct_size;
    unsupported();
    cap = good;
    cap.id = XIAOTAI_CHIP_SYSTEM;
    unsupported();
    cap = good;
    cap.major = 2;
    unsupported();
    cap = good;
    cap.ops = NULL;
    unsupported();
    cap = good;
    --cap.ops_size;
    unsupported();
    cap = good;
    --cap.limit;
    unsupported();
    cap = good;
    ops.open = NULL;
    unsupported();
    ops.open = unused_open;
    ops.transfer = NULL;
    unsupported();
    ops.transfer = transfer;
    ops.close = NULL;
    unsupported();
    ops.close = unused_close;
}

static void inactive(void)
{
    cst820_point_t p = {CST820_DOWN, 7, 8};
    unsigned before = calls;
    EXPECT(cst820_read(&dev, &p, 17), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(cst820_sleep(&dev, 17), XIAOTAI_ERR_INVALID_STATE);
    assert(calls == before && p.event == CST820_DOWN && p.x == 7 && p.y == 8);
}

static void arguments(void)
{
    cst820_point_t p;
    EXPECT(cst820_driver.open(NULL, query, &bus, &cfg, 17), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_driver.open(&dev, NULL, &bus, &cfg, 17), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_driver.open(&dev, query, NULL, &cfg, 17), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_driver.open(&dev, query, &bus, NULL, 17), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_read(NULL, &p, 17), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_read(&dev, NULL, 17), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_sleep(NULL, 17), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_wake(NULL, 17), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_close(NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(cst820_wake(&dev, 17), XIAOTAI_ERR_INVALID_STATE);
    inactive();
    cfg.address = 0x2a;
    EXPECT(OPEN(), XIAOTAI_ERR_INVALID_ARG);
    cfg.address = 0x115;
    EXPECT(OPEN(), XIAOTAI_ERR_INVALID_ARG);
    cfg.address = 0x15;
    cfg.width = 0;
    EXPECT(OPEN(), XIAOTAI_ERR_INVALID_ARG);
    cfg.width = 4097;
    EXPECT(OPEN(), XIAOTAI_ERR_INVALID_ARG);
    cfg.width = 360;
    cfg.height = 0;
    EXPECT(OPEN(), XIAOTAI_ERR_INVALID_ARG);
    cfg.height = 4097;
    EXPECT(OPEN(), XIAOTAI_ERR_INVALID_ARG);
    cfg.height = 448;
    assert(!calls);
}

static void detach(void)
{
    unsigned before = calls;
    EXPECT(cst820_close(&dev), 0);
    EXPECT(cst820_close(&dev), 0);
    assert(dev.state == CST820_CLOSED && !dev.bus && !dev.i2c && calls == before);
}

static void identify(void)
{
    for (unsigned id = 0; id < 256; ++id) {
        chip = (uint8_t)id;
        unsigned before = calls;
        if (id >= 0xb4 && id <= 0xb7) {
            EXPECT(OPEN(), 0);
            assert(calls == before + 2 && dev.state == CST820_ACTIVE);
            detach();
        } else {
            EXPECT(OPEN(), XIAOTAI_ERR_INVALID_RESPONSE);
            assert(calls == before + 1 && dev.state == CST820_CLOSED);
        }
    }
    chip = 0xb7;
}

static void frames(void)
{
    cst820_point_t p;
    EXPECT(OPEN(), 0);
    EXPECT(OPEN(), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(cst820_wake(&dev, 17), XIAOTAI_ERR_INVALID_STATE);
    report[0] = 1;
    EXPECT(cst820_read(&dev, &p, 17), 0);
    assert(p.event == CST820_DOWN && !p.x && !p.y);
    report[1] = 0x81;
    report[2] = 103;
    report[3] = 0x11;
    report[4] = 191;
    EXPECT(cst820_read(&dev, &p, 17), 0);
    assert(p.event == CST820_CONTACT && p.x == 359 && p.y == 447);
    ++report[2];
    EXPECT(cst820_read(&dev, &p, 17), XIAOTAI_ERR_INVALID_RESPONSE);
    --report[2];
    ++report[4];
    EXPECT(cst820_read(&dev, &p, 17), XIAOTAI_ERR_INVALID_RESPONSE);
    --report[4];
    report[0] = 2;
    EXPECT(cst820_read(&dev, &p, 17), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(dev.state == CST820_ACTIVE && !cst820_needs_recovery(&dev));
    report[0] = 1;
    nack = true;
    EXPECT(cst820_read(&dev, &p, 17), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(dev.state == CST820_RECOVERY && cst820_needs_recovery(&dev));
    assert(p.event == CST820_CONTACT && p.x == 359 && p.y == 447);
    inactive();
    nack = false;
    EXPECT(cst820_wake(&dev, 17), 0);
    assert(!cst820_needs_recovery(&dev));
    report[1] = 0xc1;
    EXPECT(cst820_read(&dev, &p, 17), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(p.event == CST820_CONTACT && p.x == 359 && p.y == 447);
    report[1] = 0x41;
    EXPECT(cst820_read(&dev, &p, 17), 0);
    assert(p.event == CST820_UP && p.x == 359 && p.y == 447);
    report[0] = 0;
    EXPECT(cst820_read(&dev, &p, 17), 0);
    assert(p.event == CST820_UP && !p.x && !p.y);
    detach();
    cfg.width = cfg.height = 4096;
    EXPECT(OPEN(), 0);
    memset(report, 0xff, sizeof report);
    report[0] = 1;
    report[1] = 0x0f;
    EXPECT(cst820_read(&dev, &p, 17), 0);
    assert(p.event == CST820_DOWN && p.x == 4095 && p.y == 4095);
    detach();
}

static void lifecycle(void)
{
    for (int i = 0; i < 100; ++i) {
        cfg.auto_sleep = i % 2;
        EXPECT(OPEN(), 0);
        EXPECT(cst820_sleep(&dev, 17), 0);
        assert(dev.state == CST820_SLEEP);
        inactive();
        EXPECT(OPEN(), XIAOTAI_ERR_INVALID_STATE);
        if (i % 2 == 0) {
            EXPECT(cst820_wake(&dev, 17), 0);
            assert(dev.state == CST820_ACTIVE);
        }
        detach();
    }

    cfg.reset = reset;
    cfg.ctx = &bus;
    unsigned before = calls;
    fault = 256;
    EXPECT(OPEN(), XIAOTAI_FAIL);
    assert(dev.state == CST820_CLOSED && calls == before && resets == 1);
    fault = 0xa7;
    EXPECT(OPEN(), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CST820_CLOSED);
    fault = 0xfe;
    EXPECT(OPEN(), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CST820_CLOSED);
    fault = -1;
    EXPECT(OPEN(), 0);
    EXPECT(cst820_sleep(&dev, 17), 0);
    detach();
    EXPECT(OPEN(), 0);
    assert(resets == 5 && dev.state == CST820_ACTIVE);
    unsigned opened = resets;
    fault = 0xa5;
    EXPECT(cst820_sleep(&dev, 17), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CST820_RECOVERY);
    inactive();
    EXPECT(OPEN(), XIAOTAI_ERR_INVALID_STATE);
    fault = 256;
    EXPECT(cst820_wake(&dev, 17), XIAOTAI_FAIL);
    fault = 0xa7;
    EXPECT(cst820_wake(&dev, 17), XIAOTAI_ERR_TIMEOUT);
    fault = 0xfe;
    EXPECT(cst820_wake(&dev, 17), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CST820_RECOVERY);
    fault = -1;
    EXPECT(cst820_wake(&dev, 17), 0);
    assert(resets == opened + 4 && dev.state == CST820_ACTIVE);
    EXPECT(cst820_sleep(&dev, 17), 0);
    before = calls;
    chip = 0;
    EXPECT(cst820_wake(&dev, 17), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(calls == before + 1 && dev.state == CST820_RECOVERY);
    chip = 0xb7;
    EXPECT(cst820_wake(&dev, 17), 0);
    assert(resets == opened + 6);
    fault = 2;
    cst820_point_t p = {CST820_UP, 1, 2};
    EXPECT(cst820_read(&dev, &p, 17), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == CST820_RECOVERY && p.event == CST820_UP && p.x == 1 && p.y == 2);
    inactive();
    detach();
    fault = -1;
    EXPECT(OPEN(), 0);
    detach();
}

int main(void)
{
    int model = strcmp(cst820_driver.model, "CST820");
    assert(!model);
    arguments();
    capabilities();
    identify();
    frames();
    lifecycle();
    return 0;
}
