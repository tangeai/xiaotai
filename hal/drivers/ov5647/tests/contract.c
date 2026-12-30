// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../ov5647.h"

struct xiaotai_i2c { unsigned calls; };
static struct xiaotai_i2c bus;
static ov5647_t dev;
static uint8_t regs[65536];
static unsigned fail_at, fail_again, delays;
static uint32_t writes[256];
static unsigned count;

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == 0x36 && ms == 50 && tx);
    assert((n == 2 && rx && len == 1) || (n == 3 && !rx && !len));
    unsigned reg = tx[0] * 256u + tx[1];
    ++b->calls;
    if (rx) {
        assert(reg == 0x300a || reg == 0x300b);
        *rx = regs[reg];
    } else {
        assert(count < sizeof(writes) / sizeof(*writes));
        writes[count++] = (reg << 8) | tx[2];
        regs[reg] = tx[2]; // Even a timed-out write may have landed.
    }
    if (b->calls == fail_at)
        return XIAOTAI_ERR_TIMEOUT;
    return b->calls == fail_again ? XIAOTAI_FAIL : 0;
}

static xiaotai_i2c_ops_t ops = {.transfer = transfer};
static bool missing_cap;
static xiaotai_chip_cap_t cap = {.struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C,
                                 .major = 1, .limit = 3, .ops_size = sizeof(ops), .ops = &ops};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return missing_cap ? NULL : &cap;
}

static void delay(uint32_t ms)
{
    assert(ms >= 10 && count == 2 && writes[1] == 0x010301);
    ++delays;
}

static void expect(int result, int expected)
{
    assert(result == expected);
}

static int start(void)
{
    return ov5647_driver.open(&dev, query, &bus, delay, 0x2ab, 50);
}

static void check_capabilities(void)
{
    const xiaotai_chip_cap_t valid = cap;
    missing_cap = true;
    expect(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    missing_cap = false;
    --cap.struct_size;
    expect(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    cap = valid;
    ++cap.id;
    expect(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    cap = valid;
    ++cap.major;
    expect(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    cap = valid;
    cap.limit = 2;
    expect(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    cap = valid;
    cap.ops = NULL;
    expect(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    cap = valid;
    --cap.ops_size;
    expect(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    cap = valid;
    ops.transfer = NULL;
    expect(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    ops.transfer = transfer;
    assert(!bus.calls && dev.state == OV5647_CLOSED);
}

static void check_gain(uint32_t gain, uint8_t hi, uint8_t lo)
{
    count = 0;
    expect(ov5647_driver.open(&dev, query, &bus, delay, gain, 50), 0);
    assert(regs[0x3a18] == hi && regs[0x3a19] == lo);
    unsigned before = bus.calls;
    expect(ov5647_stream(&dev, false, 50), 0);
    expect(ov5647_close(&dev, 50), 0);
    assert(bus.calls == before && dev.state == OV5647_CLOSED);
}

static void check_stream_failure(bool enable)
{
    count = 0;
    expect(start(), 0);
    if (!enable) {
        expect(ov5647_stream(&dev, true, 50), 0);
        unsigned before = bus.calls;
        expect(ov5647_stream(&dev, true, 50), 0);
        assert(bus.calls == before);
    }
    fail_at = bus.calls + 1;
    fail_again = enable ? fail_at + 1 : 0;
    expect(ov5647_stream(&dev, enable, 50), XIAOTAI_ERR_TIMEOUT);
    unsigned failed = fail_at + (enable ? 1u : 0u);
    assert(bus.calls == failed && writes[count - 1] == 0x010000);
    assert(dev.state == OV5647_CLOSE_ONLY && dev.bus == &bus);
    expect(start(), XIAOTAI_ERR_INVALID_STATE);
    expect(ov5647_stream(&dev, true, 50), XIAOTAI_ERR_INVALID_STATE);
    expect(ov5647_stream(&dev, false, 50), XIAOTAI_ERR_INVALID_STATE);
    assert(bus.calls == failed);
    expect(ov5647_close(&dev, 50), 0);
    assert(bus.calls == failed + 1 && writes[count - 1] == 0x010000);
    assert(dev.state == OV5647_CLOSED && !dev.bus);
    fail_at = fail_again = 0;
}

int main(void)
{
    assert(strcmp(ov5647_driver.model, "ov5647") == 0);
    expect(ov5647_driver.open(NULL, query, &bus, delay, 16, 50), XIAOTAI_ERR_INVALID_ARG);
    expect(ov5647_driver.open(&dev, NULL, &bus, delay, 16, 50), XIAOTAI_ERR_INVALID_ARG);
    expect(ov5647_driver.open(&dev, query, NULL, delay, 16, 50), XIAOTAI_ERR_INVALID_ARG);
    expect(ov5647_driver.open(&dev, query, &bus, NULL, 16, 50), XIAOTAI_ERR_INVALID_ARG);
    expect(ov5647_driver.open(&dev, query, &bus, delay, 15, 50), XIAOTAI_ERR_INVALID_ARG);
    expect(ov5647_driver.open(&dev, query, &bus, delay, 1024, 50), XIAOTAI_ERR_INVALID_ARG);
    expect(ov5647_stream(NULL, true, 50), XIAOTAI_ERR_INVALID_ARG);
    expect(ov5647_close(NULL, 50), XIAOTAI_ERR_INVALID_ARG);
    check_capabilities();
    regs[0x300b] = 0x47;
    expect(start(), XIAOTAI_ERR_INVALID_RESPONSE);
    regs[0x300a] = 0x56;
    regs[0x300b] = 0x46;
    expect(start(), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(!count);
    regs[0x300b] = 0x47;

    check_stream_failure(true);
    check_stream_failure(false);
    check_gain(0x10, 0, 0x10);
    check_gain(0x3ff, 3, 0xff);

    for (fail_at = 1; fail_at <= 6; ++fail_at) {
        bus.calls = count = delays = 0;
        expect(start(), XIAOTAI_ERR_TIMEOUT);
        assert(bus.calls == fail_at + (fail_at >= 3));
        assert(delays == (fail_at >= 4));
        if (fail_at >= 3)
            assert(writes[count - 1] == 0x010000);
        expect(ov5647_stream(&dev, true, 50), XIAOTAI_ERR_INVALID_STATE);
        expect(ov5647_close(&dev, 50), 0);
    }

    bus.calls = count = 0;
    fail_at = 5;
    fail_again = 6;
    expect(start(), XIAOTAI_ERR_TIMEOUT);
    expect(start(), XIAOTAI_ERR_INVALID_STATE);
    expect(ov5647_stream(&dev, true, 50), XIAOTAI_ERR_INVALID_STATE);
    expect(ov5647_close(&dev, 50), 0);
    assert(bus.calls == 7 && writes[count - 1] == 0x010000);

    fail_at = fail_again = count = delays = 0;
    expect(start(), 0);
    assert(count == 4 && delays == 1 && writes[0] == 0x010000 && writes[1] == 0x010301);
    assert(writes[2] == 0x3a1802 && writes[3] == 0x3a19ab);
    expect(start(), XIAOTAI_ERR_INVALID_STATE);
    for (unsigned i = 0; i < 100; ++i) {
        expect(ov5647_stream(&dev, true, 50), 0);
        assert(regs[0x100] == 1);
        expect(ov5647_stream(&dev, false, 50), 0);
        assert(regs[0x100] == 0);
    }
    fail_at = bus.calls + 1;
    expect(ov5647_stream(&dev, true, 50), XIAOTAI_ERR_TIMEOUT);
    assert(regs[0x100] == 0);
    expect(ov5647_close(&dev, 50), 0);
    count = 0;
    expect(start(), 0);
    expect(ov5647_stream(&dev, true, 50), 0);
    fail_at = bus.calls + 1;
    expect(ov5647_close(&dev, 50), XIAOTAI_ERR_TIMEOUT);
    expect(ov5647_stream(&dev, true, 50), XIAOTAI_ERR_INVALID_STATE);
    expect(ov5647_close(&dev, 50), 0);
    unsigned done = bus.calls;
    expect(ov5647_close(&dev, 50), 0);
    assert(bus.calls == done && !regs[0x100]);
    return 0;
}
