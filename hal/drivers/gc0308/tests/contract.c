// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../gc0308.h"

struct xiaotai_i2c {
    uint8_t regs[2][256], page;
    unsigned calls, fail, fail_again, resets, delays;
};

static xiaotai_i2c_t bus;

static void delay(uint32_t ms)
{
    assert(ms >= 5 && bus.resets == bus.delays + 1);
    bus.delays++;
}

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == 0x21 && tx && ms);
    assert(b->delays == b->resets);
    b->calls++;
    if (n == 2 && tx[0] == 0xfe && tx[1] == 0x80)
        b->resets++;
    if (b->calls == b->fail || b->calls == b->fail_again)
        return XIAOTAI_ERR_TIMEOUT;
    if (rx) {
        assert(n == 1 && len == 1);
        *rx = b->regs[b->page][tx[0]];
    } else {
        assert(n == 2 && !len);
        if (tx[0] == 0xfe) {
            if (tx[1] == 0x80) {
                assert(b->calls == 3);
            } else {
                assert(tx[1] <= 1);
                b->page = tx[1];
            }
        } else {
            b->regs[b->page][tx[0]] = tx[1];
        }
    }
    return XIAOTAI_OK;
}

static const xiaotai_i2c_ops_t ops = {.transfer = transfer};

#define EXPECT(call, expected) do { int result = (call); assert(result == (expected)); } while (0)

static void prepare(void)
{
    bus = (xiaotai_i2c_t){.page = 1};
    bus.regs[0][0] = 0x9b;
}

static void quiet(void)
{
    assert(!bus.page && !bus.regs[0][0x25] && (bus.regs[0][0x1a] & 1));
}

int main(void)
{
    gc0308_t d = {0};
    const xiaotai_i2c_ops_t empty = {0};
    int same = strcmp(gc0308_driver.model, "GC0308");
    assert(!same);
    EXPECT(gc0308_driver.open(NULL, &ops, &bus, delay), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_driver.open(&d, NULL, &bus, delay), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_driver.open(&d, &empty, &bus, delay), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_driver.open(&d, &ops, NULL, delay), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_driver.open(&d, &ops, &bus, NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_standby(NULL, true), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_close(NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_standby(&d, false), XIAOTAI_ERR_INVALID_STATE);
    assert(!bus.calls);
    EXPECT(gc0308_driver.open(&d, &ops, &bus, delay), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(bus.calls == 2 && !bus.resets);

    prepare();
    EXPECT(gc0308_driver.open(&d, &ops, &bus, delay), XIAOTAI_OK);
    EXPECT(gc0308_driver.open(&d, &ops, &bus, delay), XIAOTAI_ERR_INVALID_STATE);
    assert(bus.resets == 1 && bus.delays == 1 && !bus.page);
    assert(bus.regs[0][0x24] == 0xa2 && bus.regs[0][0x25] == 15);
    assert(bus.regs[0][0x1a] == 0x2a && bus.regs[1][0x1a] == 0xd8);
    assert(bus.regs[1][0x54] == 0x22 && bus.regs[0][0xeb] == 0xe0);
    unsigned count = bus.calls;
    assert(count > 240);
    for (unsigned i = 0; i < 100; i++) {
        EXPECT(gc0308_standby(&d, true), XIAOTAI_OK);
        quiet();
        unsigned before = bus.calls;
        EXPECT(gc0308_standby(&d, true), XIAOTAI_OK);
        assert(bus.calls == before);
        EXPECT(gc0308_standby(&d, false), XIAOTAI_OK);
        assert(bus.regs[0][0x25] == 15 && bus.regs[0][0x1a] == 0x2a);
        before = bus.calls;
        EXPECT(gc0308_standby(&d, false), XIAOTAI_OK);
        assert(bus.calls == before);
    }
    bus.fail = bus.calls + 3;
    EXPECT(gc0308_close(&d), XIAOTAI_ERR_TIMEOUT);
    EXPECT(gc0308_close(&d), XIAOTAI_OK);
    quiet();
    unsigned before = bus.calls;
    EXPECT(gc0308_close(&d), XIAOTAI_OK);
    assert(bus.calls == before);

    for (unsigned i = 1; i <= count; i++) {
        prepare();
        bus.fail = i;
        EXPECT(gc0308_driver.open(&d, &ops, &bus, delay), XIAOTAI_ERR_TIMEOUT);
        if (i > 2)
            quiet();
        else
            assert(bus.calls == i);
        EXPECT(gc0308_standby(&d, false), XIAOTAI_ERR_INVALID_STATE);
    }
    prepare();
    bus.fail = 180;
    bus.fail_again = 181;
    EXPECT(gc0308_driver.open(&d, &ops, &bus, delay), XIAOTAI_ERR_TIMEOUT);
    EXPECT(gc0308_standby(&d, false), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(gc0308_close(&d), XIAOTAI_OK);
    quiet();
    return 0;
}
