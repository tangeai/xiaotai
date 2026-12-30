// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../gc0308.h"
#include "xiaotai/port/os.h"

struct xiaotai_i2c {
    uint8_t regs[2][256], page;
    unsigned calls, fail, fail_again, resets, delays;
    unsigned analog_write, output_write;
};

static xiaotai_i2c_t bus;

void xiaotai_delay_ms(uint32_t ms)
{
    assert(ms == 5 && bus.resets == bus.delays + 1);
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
    if (n == 2 && !b->page) {
        if (tx[0] == 0x25)
            b->output_write = b->calls;
        if (tx[0] == 0x1a)
            b->analog_write = b->calls;
    }
    if (b->calls == b->fail_again)
        return XIAOTAI_ERR_BUSY;
    if (b->calls == b->fail)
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
static const xiaotai_chip_cap_t valid = {
    .struct_size = sizeof valid, .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 2, .ops_size = sizeof ops, .ops = &ops
};
static const xiaotai_chip_cap_t *cap = &valid;

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return cap;
}

#define EXPECT(call, expected) do { int result = (call); assert(result == (expected)); } while (0)

static void check_caps(void)
{
    const xiaotai_i2c_ops_t empty = {0};
    gc0308_t d = {0};
    xiaotai_chip_cap_t bad[] = {valid, valid, valid, valid, valid, valid, valid};
    bad[0].struct_size--;
    bad[1].id++;
    bad[2].major++;
    bad[3].limit--;
    bad[4].ops_size--;
    bad[5].ops = NULL;
    bad[6].ops = &empty;
    cap = NULL;
    EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_ERR_NOT_SUPPORTED);
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; ++i) {
        cap = &bad[i];
        EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_ERR_NOT_SUPPORTED);
        assert(!bus.calls && !bus.delays && d.state == GC0308_CLOSED && !d.bus && !d.ops);
    }
    cap = &valid;
}

static void prepare(void)
{
    bus = (xiaotai_i2c_t){.page = 1};
    bus.regs[0][0] = 0x9b;
}

static void quiet(void)
{
    assert(!bus.page && !bus.regs[0][0x25] && (bus.regs[0][0x1a] & 1));
}

static void check_failure(bool idle, unsigned step, bool double_fault)
{
    gc0308_t d = {0};
    prepare();
    EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_OK);
    if (!idle)
        EXPECT(gc0308_standby(&d, true), XIAOTAI_OK);
    bus.fail = bus.calls + step;
    if (double_fault)
        bus.fail_again = bus.calls + 4;
    EXPECT(gc0308_standby(&d, idle), XIAOTAI_ERR_TIMEOUT);
    if (idle && step == 2) {
        assert(bus.output_write == bus.fail && bus.analog_write == bus.fail + 2);
        assert(bus.regs[0][0x1a] == (double_fault ? 0x2a : 0x2b));
    }
    assert(d.state == GC0308_CLOSE_ONLY);
    unsigned before = bus.calls;
    EXPECT(gc0308_standby(&d, true), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(gc0308_standby(&d, false), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_ERR_INVALID_STATE);
    assert(bus.calls == before);
    EXPECT(gc0308_close(&d), XIAOTAI_OK);
    quiet();
    assert(d.state == GC0308_CLOSED);
    prepare();
    EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_OK);
    EXPECT(gc0308_standby(&d, true), XIAOTAI_OK);
    before = bus.calls;
    EXPECT(gc0308_close(&d), XIAOTAI_OK);
    assert(bus.calls == before && d.state == GC0308_CLOSED);
}

int main(void)
{
    gc0308_t d = {0};
    int same = strcmp(gc0308_driver.model, "GC0308");
    assert(!same);
    EXPECT(gc0308_driver.open(NULL, query, &bus), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_driver.open(&d, NULL, &bus), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_driver.open(&d, query, NULL), XIAOTAI_ERR_INVALID_ARG);
    check_caps();
    EXPECT(gc0308_standby(NULL, true), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_close(NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(gc0308_standby(&d, false), XIAOTAI_ERR_INVALID_STATE);
    assert(!bus.calls);
    EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_ERR_INVALID_RESPONSE);
    assert(bus.calls == 2 && !bus.resets);

    prepare();
    EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_OK);
    EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_ERR_INVALID_STATE);
    assert(bus.resets == 1 && bus.delays == 1 && !bus.page);
    assert(bus.regs[0][0x24] == 0xa2 && bus.regs[0][0x25] == 15);
    assert(bus.regs[0][0x1a] == 0x2a && bus.regs[1][0x1a] == 0xd8);
    assert(bus.regs[1][0x54] == 0x22 && bus.regs[0][0xeb] == 0xe0);
    unsigned count = bus.calls;
    assert(count > 240);
    for (unsigned i = 0; i < 100; i++) {
        unsigned start = bus.calls;
        EXPECT(gc0308_standby(&d, true), XIAOTAI_OK);
        assert(bus.output_write == start + 2 && bus.analog_write == start + 4);
        assert(bus.regs[0][0x1a] == 0x2b);
        quiet();
        unsigned before = bus.calls;
        EXPECT(gc0308_standby(&d, true), XIAOTAI_OK);
        assert(bus.calls == before);
        EXPECT(gc0308_standby(&d, false), XIAOTAI_OK);
        assert(bus.analog_write == before + 3 && bus.output_write == before + 4);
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

    for (unsigned step = 1; step <= 4; ++step) {
        check_failure(true, step, false);
        check_failure(false, step, false);
    }
    check_failure(true, 2, true);
    for (unsigned i = 1; i <= count; i++) {
        prepare();
        bus.fail = i;
        EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_ERR_TIMEOUT);
        if (i > 2)
            quiet();
        else
            assert(bus.calls == i);
        EXPECT(gc0308_standby(&d, false), XIAOTAI_ERR_INVALID_STATE);
    }
    prepare();
    bus.fail = 180;
    bus.fail_again = 181;
    EXPECT(gc0308_driver.open(&d, query, &bus), XIAOTAI_ERR_TIMEOUT);
    EXPECT(gc0308_standby(&d, false), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(gc0308_close(&d), XIAOTAI_OK);
    quiet();
    return 0;
}
