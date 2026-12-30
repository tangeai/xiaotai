// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../rx8025t.h"

struct xiaotai_i2c { uint8_t reg[16]; };
static struct xiaotai_i2c bus;
static rx8025t_t dev;
static unsigned calls, fail_at, reads, writes;
static const rx8025t_time_t leap = {2024, 2, 29, 4, 23, 59, 58};
static const uint8_t raw[] = {0x58, 0x59, 0x23, 0x10, 0x29, 2, 0x24};

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == 0x32 && ms == 17 && tx && n);
    assert(rx ? n == 1 && len : n > 1 && !len);
    unsigned reg = tx[0];
    assert(reg + n - 1 + len <= 16);
    if (reg < 7) {
        assert(reg == 0 && (rx ? len == 7 : n == 8));
        if (rx) ++reads;
        else ++writes;
    }
    int nested = rx8025t_close(&dev);
    assert(nested == XIAOTAI_ERR_BUSY);
    ++calls;
    if (rx) memcpy(rx, b->reg + reg, len);
    if (calls == fail_at) return XIAOTAI_ERR_TIMEOUT;
    for (unsigned i = 1; i < n; ++i, ++reg) {
        if (reg == 14) b->reg[reg] &= tx[i];
        else b->reg[reg] = tx[i];
    }
    return 0;
}

static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 8, .ops_size = sizeof(ops), .ops = &ops
};

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    return id == XIAOTAI_CHIP_I2C ? &cap : NULL;
}

static int start(void)
{
    return rx8025t_driver.open(&dev, query, &bus, 17);
}

static void invalid(void)
{
    const rx8025t_time_t bad[] = {
        {1999,1,1,0,0,0,0}, {2100,1,1,0,0,0,0}, {2024,0,1,0,0,0,0},
        {2024,13,1,0,0,0,0}, {2024,1,0,0,0,0,0}, {2024,4,31,0,0,0,0},
        {2023,2,29,0,0,0,0}, {2024,2,30,0,0,0,0}, {2024,1,1,7,0,0,0},
        {2024,1,1,0,24,0,0}, {2024,1,1,0,0,60,0}, {2024,1,1,0,0,0,60}
    };
    unsigned before = calls;
    for (size_t i = 0; i < sizeof(bad)/sizeof(*bad); ++i) {
        int e = rx8025t_write(&dev, &bad[i], 17);
        assert(e == XIAOTAI_ERR_INVALID_ARG);
    }
    assert(calls == before);
    const uint8_t corrupt[][2] = {
        {0,0x1a}, {1,0x60}, {2,0x24}, {3,0}, {3,3}, {3,0x80},
        {4,0x30}, {5,0x0a}, {6,0xa0}, {6,0x23}
    };
    for (size_t i = 0; i < sizeof(corrupt)/sizeof(*corrupt); ++i) {
        memcpy(bus.reg, raw, sizeof(raw));
        bus.reg[corrupt[i][0]] = corrupt[i][1];
        rx8025t_time_t out = {0};
        int e = rx8025t_read(&dev, &out, 17);
        assert(e == XIAOTAI_ERR_INVALID_RESPONSE && !out.year);
    }
}

int main(void)
{
    rx8025t_time_t out = {0};
    uint8_t flags = 99;
    int e = rx8025t_driver.open(NULL, query, &bus, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = rx8025t_driver.open(&dev, NULL, &bus, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = rx8025t_driver.open(&dev, query, NULL, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = rx8025t_read(&dev, NULL, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = rx8025t_write(&dev, NULL, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = rx8025t_flags(&dev, NULL, 17);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    e = rx8025t_close(NULL);
    assert(e == XIAOTAI_ERR_INVALID_ARG);
    cap.limit = 7;
    e = start();
    assert(e == XIAOTAI_ERR_NOT_SUPPORTED && !calls);
    cap.limit = 8;
    bus.reg[14] = 3;
    for (unsigned i = 1; i <= 4; ++i) {
        fail_at = calls + i;
        e = start();
        assert(e == XIAOTAI_ERR_TIMEOUT && !dev.bus);
    }
    e = start();
    assert(!e && !bus.reg[13] && bus.reg[15] == 0x40);
    e = start();
    assert(e == XIAOTAI_ERR_BUSY);
    e = rx8025t_flags(&dev, &flags, 17);
    assert(!e && flags == (RX8025T_VLF | RX8025T_VDET));
    e = rx8025t_read(&dev, &out, 17);
    assert(e == XIAOTAI_ERR_INVALID_STATE && !out.year);
    bus.reg[14] |= 0x38;
    for (unsigned i = 1; i <= 6; ++i) {
        fail_at = calls + i;
        e = rx8025t_write(&dev, &leap, 17);
        assert(e == XIAOTAI_ERR_TIMEOUT && bus.reg[14] == 0x3b);
    }
    writes = reads = 0;
    e = rx8025t_write(&dev, &leap, 17);
    assert(!e && writes == 1 && !memcmp(bus.reg, raw, sizeof(raw)));
    assert(bus.reg[14] == 0x38);
    bus.reg[14] |= 1;
    e = rx8025t_flags(&dev, &flags, 17);
    assert(!e && flags == RX8025T_VDET);
    e = rx8025t_read(&dev, &out, 17);
    assert(!e && reads == 1 && out.year == 2024 && out.month == 2 && out.day == 29);
    assert(out.weekday == 4 && out.hour == 23 && out.minute == 59 && out.second == 58);
    out.year = 2001;
    for (unsigned i = 1; i <= 2; ++i) {
        fail_at = calls + i;
        e = rx8025t_read(&dev, &out, 17);
        assert(e == XIAOTAI_ERR_TIMEOUT && out.year == 2001);
    }
    fail_at = calls + 1;
    e = rx8025t_flags(&dev, &flags, 17);
    assert(e == XIAOTAI_ERR_TIMEOUT && flags == 1);
    invalid();
    // A fresh loss of power while open also invalidates control registers.
    bus.reg[13] = 0xff;
    bus.reg[14] = RX8025T_VLF;
    bus.reg[15] = 0xff;
    const rx8025t_time_t epoch = {2000, 2, 29, 2, 0, 0, 0};
    e = rx8025t_write(&dev, &epoch, 17);
    assert(!e && !bus.reg[13] && !bus.reg[14] && bus.reg[15] == 0x40);
    e = rx8025t_read(&dev, &out, 17);
    assert(!e && out.year == 2000 && out.day == 29 && out.weekday == 2);
    e = rx8025t_close(&dev);
    assert(!e);
    e = rx8025t_close(&dev);
    assert(!e);
    e = rx8025t_read(&dev, &out, 17);
    assert(e == XIAOTAI_ERR_INVALID_STATE);
    memcpy(bus.reg, raw, sizeof(raw));
    bus.reg[7] = 42;
    e = start();
    assert(!e && bus.reg[7] == 42 && !memcmp(bus.reg, raw, sizeof(raw)));
    e = rx8025t_close(&dev);
    assert(!e);
    return 0;
}
