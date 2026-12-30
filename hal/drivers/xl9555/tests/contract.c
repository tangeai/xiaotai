// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../xl9555.h"

#define CHECK(call, expected) do { int result = (call); assert(result == (expected)); } while (0)
#define ARG XIAOTAI_ERR_INVALID_ARG
#define STATE XIAOTAI_ERR_INVALID_STATE
#define IO XIAOTAI_ERR_INVALID_RESPONSE

static xl9555_t dev;
static struct xiaotai_i2c { int unused; } bus;
static xl9555_config_t cfg = {0x20, 0x8103, 0x8002, 0x4210};
static unsigned count, fail_at, second_failure;
static uint8_t regs[8], trace[64][2];
static bool missing;

static int transfer(xiaotai_i2c_t *handle, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(handle == &bus && addr == cfg.address && ms == 100);
    assert(tx && tx[0] < 8 && count < 64);
    CHECK(xl9555_close(&dev), XIAOTAI_ERR_BUSY);
    trace[count][0] = tx[0];
    if (rx) {
        assert(n == 1 && len == 1);
        *rx = regs[tx[0]];
    } else {
        assert(n == 2 && !len && tx[0] >= 2);
        trace[count][1] = regs[tx[0]] = tx[1];
    }
    /* A failed write may already have reached the chip. */
    ++count;
    if (count == second_failure) return XIAOTAI_ERR_TIMEOUT;
    return count == fail_at ? IO : 0;
}

static xiaotai_i2c_ops_t ops = {.open = NULL, .transfer = transfer, .close = NULL};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 2, .ops_size = sizeof(ops), .ops = &ops
};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return missing ? NULL : &cap;
}

#define START() xl9555_driver.open(&dev, query, &bus, &cfg)

static void validation(void)
{
    CHECK(xl9555_driver.open(NULL, query, &bus, &cfg), ARG);
    CHECK(xl9555_driver.open(&dev, NULL, &bus, &cfg), ARG);
    CHECK(xl9555_driver.open(&dev, query, NULL, &cfg), ARG);
    CHECK(xl9555_driver.open(&dev, query, &bus, NULL), ARG);
    CHECK(xl9555_close(NULL), ARG);
    CHECK(xl9555_read(NULL, XL9555_PINS, &cfg.levels), ARG);
    CHECK(xl9555_write(NULL, 1, 1), ARG);
    CHECK(xl9555_write_pin(NULL, 0, 1), ARG);
    CHECK(xl9555_direction(NULL, 1, 1, 1), ARG);
    CHECK(xl9555_invert(NULL, 1, 1), ARG);
    CHECK(xl9555_close(&dev), 0);
    CHECK(xl9555_write(&dev, 1, 1), STATE);
    const xl9555_config_t good = cfg;
    cfg.address = 0x1f; CHECK(START(), ARG);
    cfg.address = 0x28; CHECK(START(), ARG);
    cfg.address = 0x120; CHECK(START(), ARG);
    cfg = good; cfg.outputs = 65536; CHECK(START(), ARG);
    cfg = good; cfg.levels = 65536; CHECK(START(), ARG);
    cfg = good; cfg.invert = 65536; CHECK(START(), ARG);
    cfg = good; cfg.levels |= 0x0004; CHECK(START(), ARG);
    assert(dev.state == XL9555_CLOSED && !dev.bus && !count);
    cfg = good;
    const xiaotai_chip_cap_t valid = cap;
    const xiaotai_i2c_ops_t full = ops;
    for (int i = 0; i < 8; ++i) {
        switch (i) {
        case 0: missing = true; break;
        case 1: cap.struct_size--; break;
        case 2: cap.id++; break;
        case 3: cap.major++; break;
        case 4: cap.limit--; break;
        case 5: cap.ops_size--; break;
        case 6: cap.ops = NULL; break;
        case 7: ops.transfer = NULL; break;
        }
        CHECK(START(), XIAOTAI_ERR_NOT_SUPPORTED);
        assert(dev.state == XL9555_CLOSED && !dev.bus);
        cap = valid; ops = full; missing = false;
    }
    assert(!count);
}

static void normal(void)
{
    const uint8_t init[][2] = {
        {6,255},{7,255},{2,2},{3,128},{4,16},{5,66},{6,252},{7,126}
    };
    CHECK(START(), 0);
    assert(dev.state == XL9555_ACTIVE && count == 8 && !memcmp(trace, init, sizeof(init)));
    CHECK(START(), XIAOTAI_ERR_BUSY);
    uint32_t bits = 0;
    CHECK(xl9555_read(&dev, XL9555_PINS, NULL), ARG);
    CHECK(xl9555_read(&dev, 4, &bits), ARG);
    CHECK(xl9555_write_pin(&dev, 16, 1), ARG);
    CHECK(xl9555_write_pin(&dev, UINT32_MAX, 1), ARG);
    CHECK(xl9555_write_pin(&dev, 0, 2), ARG);
    CHECK(xl9555_write(&dev, 0, 0), ARG);
    CHECK(xl9555_write(&dev, 4, 4), STATE);
    CHECK(xl9555_write(&dev, 1, 2), ARG);
    CHECK(xl9555_direction(&dev, 1, 2, 0), ARG);
    CHECK(xl9555_direction(&dev, 1, 0, 1), ARG);
    CHECK(xl9555_invert(&dev, 65536, 0), ARG);
    CHECK(xl9555_invert(&dev, 1, 2), ARG);
    xl9555_config_t invalid = cfg;
    invalid.levels |= 0x0004;
    CHECK(xl9555_configure(&dev, &invalid), ARG);
    assert(dev.state == XL9555_ACTIVE && dev.committed.levels == cfg.levels);
    assert(count == 8);
    count = 0;
    CHECK(xl9555_write_pin(&dev, 15, 0), 0);
    CHECK(xl9555_write_pin(&dev, 0, 1), 0);
    CHECK(xl9555_write(&dev, 0x8102, 0x0100), 0);
    CHECK(xl9555_direction(&dev, 0x4201, 0x4200, 0x4000), 0);
    CHECK(xl9555_invert(&dev, 0x4211, 0x4001), 0);
    const uint8_t updates[][2] = {
        {3,0},{2,3},{2,1},{3,1},
        {6,253},{7,126},{2,1},{3,65},{4,16},{5,66},{6,253},{7,60},{4,1},{5,64}
    };
    assert(count == 14 && !memcmp(trace, updates, sizeof(updates)));
    regs[0] = 0xaa; regs[1] = 0x55;
    const uint32_t expected[] = {0x55aa, 0x4101, 0x4001, 0x3cfd};
    for (int i = 0; i < 4; ++i) {
        CHECK(xl9555_read(&dev, i, &bits), 0);
        assert(bits == expected[i]);
    }
    CHECK(xl9555_close(&dev), 0);
    CHECK(xl9555_close(&dev), 0);
    assert(count == 24 && regs[6] == 255 && regs[7] == 255);
}

static void recover(void)
{
    unsigned before = count;
    assert(dev.state == XL9555_CLOSE_ONLY && dev.bus == &bus);
    CHECK(START(), XIAOTAI_ERR_BUSY);
    CHECK(xl9555_write_pin(&dev, 0, 1), STATE);
    CHECK(xl9555_direction(&dev, 1, 1, 1), STATE);
    CHECK(xl9555_invert(&dev, 1, 1), STATE);
    uint32_t bits;
    CHECK(xl9555_read(&dev, XL9555_PINS, &bits), STATE);
    assert(count == before);
    fail_at = count + 2;
    CHECK(xl9555_close(&dev), IO);
    assert(count == fail_at && dev.state == XL9555_CLOSE_ONLY);
    fail_at = 0;
    CHECK(xl9555_close(&dev), 0);
    CHECK(xl9555_close(&dev), 0);
    assert(dev.state == XL9555_CLOSED && !dev.bus && count == before + 4);
}

static void faults(void)
{
    cfg.address = 0x27;
    for (unsigned i = 1; i <= 8; ++i) {
        count = 0; fail_at = i;
        CHECK(START(), IO);
        assert(count == i && !dev.committed.outputs && !dev.committed.levels && !dev.committed.invert);
        recover();
    }
    for (unsigned i = 0; i < 5; ++i) {
        count = 0;
        CHECK(pca9555_driver.open(&dev, query, &bus, &cfg), 0);
        fail_at = count + 2;
        uint32_t bits = 0xdead;
        switch (i) {
        case 0: CHECK(xl9555_write(&dev, 0x8001, 1), IO); break;
        case 1: CHECK(xl9555_invert(&dev, 0xffff, 0), IO); break;
        case 2:
            fail_at += 2;
            CHECK(xl9555_direction(&dev, 0xffff, 0xffff, 0), IO);
            break;
        case 3: CHECK(xl9555_read(&dev, XL9555_PINS, &bits), IO); break;
        case 4: --fail_at; CHECK(xl9555_close(&dev), IO); break;
        }
        assert(count == fail_at + (i == 2 ? 8 : 0) && bits == 0xdead);
        assert(dev.committed.outputs == cfg.outputs && dev.committed.levels == cfg.levels &&
               dev.committed.invert == cfg.invert);
        recover();
    }
}

static void reconfigure(void)
{
    xl9555_config_t next = {cfg.address, 0x4201, 0x4201, 0x8040};
    /* Only P0.0 stays driven. Both transition directions must release
     * departing outputs before writing either latch, including rollback. */
    const uint8_t forward[][2] = {
        {6,254},{7,255},{2,1},{3,66},{4,64},{5,128},{6,254},{7,189}
    };
    const uint8_t restore[][2] = {
        {6,254},{7,255},{2,2},{3,128},{4,16},{5,66},{6,252},{7,126}
    };
    for (unsigned i = 0; i <= 8; ++i) {
        count = 0;
        CHECK(START(), 0);
        count = 0;
        CHECK(xl9555_configure(NULL, &next), ARG);
        CHECK(xl9555_configure(&dev, NULL), ARG);
        next.address--;
        CHECK(xl9555_configure(&dev, &next), ARG);
        next.address++;
        assert(!count);
        fail_at = i;
        CHECK(xl9555_configure(&dev, &next), (i ? IO : 0));
        assert(!memcmp(trace, forward, i ? i * 2 : sizeof(forward)));
        if (!i) {
            assert(count == 8 && dev.committed.outputs == next.outputs);
            CHECK(xl9555_close(&dev), 0);
        } else {
            assert(count == i + 8 && !memcmp(trace + i, restore, sizeof(restore)));
            assert(dev.committed.levels == cfg.levels && dev.committed.outputs == cfg.outputs &&
                   dev.committed.invert == cfg.invert);
            CHECK(xl9555_configure(&dev, &next), STATE);
            recover();
        }
    }
    count = 0;
    CHECK(START(), 0);
    count = 0;
    fail_at = 8; second_failure = 10;
    CHECK(xl9555_configure(&dev, &next), IO);
    assert(count == 10 && !memcmp(trace + 8, restore, 4));
    second_failure = 0;
    recover();
}

int main(void)
{
    validation();
    normal();
    faults();
    reconfigure();
    return 0;
}
