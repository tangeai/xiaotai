// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../es8388.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define EXPECT(call, expected) do { int result = (call); assert(result == (expected)); } while (0)

struct xiaotai_i2c { unsigned address; };
static xiaotai_i2c_t bus = {0x10};
static es8388_t dev;
static const es8388_config_t config = {0x10, 16000, 12288000, 16, ES8388_PHILIPS};
static unsigned trace[128], used, attempts, fail, second;
enum { WAIT = 0x10000 };

static void record(unsigned event)
{
    assert(used < COUNT(trace));
    trace[used++] = event;
}

void xiaotai_delay_ms(uint32_t ms)
{
    record(WAIT + ms);
}

static int transfer(xiaotai_i2c_t *b, uint32_t addr, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t ms)
{
    assert(b == &bus && addr == bus.address && n == 2 && tx && !rx && !len && ms == 100);
    record((unsigned)tx[0] << 8 | tx[1]);
    ++attempts;
    if (attempts == fail) return XIAOTAI_ERR_TIMEOUT;
    return attempts == second ? XIAOTAI_FAIL : 0;
}

static xiaotai_i2c_ops_t ops = {.open = NULL, .transfer = transfer, .close = NULL};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = XIAOTAI_I2C_API_VERSION_MAJOR,
    .ops_size = sizeof(ops), .ops = &ops, .limit = 2
};
static const xiaotai_chip_cap_t *provider = &cap;

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return provider;
}

static int start(void)
{
    return es8388_driver.open(&dev, query, &bus, &config);
}

static void blocked(void)
{
    unsigned before = used;
    EXPECT(es8388_volume(&dev, 50), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(es8388_dac_mute(&dev, false), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(es8388_standby(&dev), XIAOTAI_ERR_INVALID_STATE);
    if (dev.state != ES8388_STANDBY)
        EXPECT(es8388_wake(&dev), XIAOTAI_ERR_INVALID_STATE);
    if (dev.state != ES8388_CLOSED) EXPECT(start(), XIAOTAI_ERR_BUSY);
    assert(used == before);
}

static void invalid(void)
{
    assert(!strcmp(es8388_driver.model, "ES8388"));
    EXPECT(es8388_driver.open(NULL, query, &bus, &config), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_driver.open(&dev, NULL, &bus, &config), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_driver.open(&dev, query, NULL, &config), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_driver.open(&dev, query, &bus, NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_volume(NULL, 0), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_dac_mute(NULL, true), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_close(NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_standby(NULL), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_wake(NULL), XIAOTAI_ERR_INVALID_ARG);
    blocked();
#define BAD(field, value) do { es8388_config_t c = config; c.field = (value); \
    EXPECT(es8388_driver.open(&dev, query, &bus, &c), XIAOTAI_ERR_INVALID_ARG); } while (0)
    BAD(address, 0x0f); BAD(address, 0x12); BAD(address, 0x20); BAD(address, 0x110);
    BAD(bits, 20); BAD(format, 0); BAD(format, 3);
    BAD(rate_hz, 0); BAD(rate_hz, 96000); BAD(mclk_hz, 12288001);
#undef BAD
    xiaotai_chip_cap_t good = cap;
    xiaotai_i2c_ops_t full = ops;
#define MISSING(field, value) do { field = (value); EXPECT(start(), XIAOTAI_ERR_NOT_SUPPORTED); \
    provider = &cap; cap = good; ops = full; } while (0)
    MISSING(provider, NULL);
    MISSING(cap.struct_size, sizeof(cap) - 1);
    MISSING(cap.id, XIAOTAI_CHIP_SPI);
    MISSING(cap.major, 2);
    MISSING(cap.limit, 1);
    MISSING(cap.ops_size, sizeof(ops) - 1);
    MISSING(cap.ops, NULL);
    MISSING(ops.transfer, NULL);
#undef MISSING
    assert(!used && !dev.bus && dev.state == ES8388_CLOSED);
}

static const unsigned init[] = {
    0x0080, WAIT+1, 0x0017, 0x0100, 0x02f3, 0x03fc, 0x04c0, 0x1936,
    0x0800, 0x0a00, 0x0b02, 0x0c0c, 0x0d06, 0x1000, 0x1100, 0x1718, 0x1806,
    0x1a60, 0x1b60, 0x27b8, 0x2ab8, 0x2b80, 0x2e1e, 0x2f1e, 0x301e, 0x311e,
    0x0200, 0x0308, WAIT+100, 0x0015, 0x043c
};
static const unsigned down[] = {0x1936, WAIT+20, 0x04c0, 0x03fc, 0x02ff, 0x011c, 0x0000};

static void check(const unsigned *expected, size_t count)
{
    assert(used == count && !memcmp(trace, expected, count * sizeof(*expected)));
    used = attempts = fail = second = 0;
}

static void finish(void)
{
    EXPECT(es8388_close(&dev), 0);
    assert(!dev.bus && !dev.i2c && dev.state == ES8388_CLOSED);
    EXPECT(es8388_close(&dev), 0);
    check(down, COUNT(down));
}

static void lifecycle(void)
{
    EXPECT(start(), 0);
    assert(dev.state == ES8388_ACTIVE);
    EXPECT(start(), XIAOTAI_ERR_BUSY);
    EXPECT(es8388_wake(&dev), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(es8388_volume(&dev, -1), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(es8388_volume(&dev, 101), XIAOTAI_ERR_INVALID_ARG);
    check(init, COUNT(init));
    EXPECT(es8388_dac_mute(&dev, false), 0);
    EXPECT(es8388_volume(&dev, 0), 0);
    EXPECT(es8388_volume(&dev, 100), 0);
    EXPECT(es8388_dac_mute(&dev, true), 0);
    EXPECT(es8388_volume(&dev, 75), 0);
    const unsigned levels[] = {0x1932, 0x1ac0, 0x1bc0, 0x1a00, 0x1b00, 0x1936, 0x1a30, 0x1b30};
    check(levels, COUNT(levels));
    EXPECT(es8388_standby(&dev), 0);
    assert(dev.state == ES8388_STANDBY);
    blocked();
    check(down, COUNT(down));
    EXPECT(es8388_wake(&dev), 0);
    unsigned expected[COUNT(init)];
    memcpy(expected, init, sizeof(init));
    expected[17] = 0x1a30;
    expected[18] = 0x1b30;
    check(expected, COUNT(expected));
    finish();

    bus.address = 0x11;
    for (unsigned rate = 44100; rate <= 48000; rate += 3900) {
        es8388_config_t c = {0x11, rate, rate * 256, 24, ES8388_LEFT_JUSTIFIED};
        EXPECT(es8388_driver.open(&dev, query, &bus, &c), 0);
        memcpy(expected, init, sizeof(init));
        expected[11] = 0x0c01; expected[12] = 0x0d02;
        expected[15] = 0x1702; expected[16] = 0x1802;
        check(expected, COUNT(expected));
        EXPECT(es8388_standby(&dev), 0);
        check(down, COUNT(down));
        finish();
    }
    bus.address = 0x10;
}

static void retry(void)
{
    assert(dev.state == ES8388_CLOSE_ONLY && dev.bus == &bus);
    blocked();
    used = attempts = 0;
    fail = 1; second = 2;
    EXPECT(es8388_close(&dev), XIAOTAI_ERR_TIMEOUT);
    assert(dev.state == ES8388_CLOSE_ONLY);
    check(down, COUNT(down));
    finish();
}

static void failures(void)
{
    for (unsigned wake = 0; wake <= 1; ++wake) {
        unsigned write = 0;
        for (size_t i = 0; i < COUNT(init); ++i) {
            if (init[i] >= WAIT) continue;
            if (wake) {
                EXPECT(start(), 0);
                check(init, COUNT(init));
                EXPECT(es8388_standby(&dev), 0);
                check(down, COUNT(down));
            }
            fail = ++write; second = fail + 1;
            EXPECT(wake ? es8388_wake(&dev) : start(), XIAOTAI_ERR_TIMEOUT);
            assert(used == i + 1 + COUNT(down));
            assert(!memcmp(trace, init, (i + 1) * sizeof(*init)));
            assert(!memcmp(trace + i + 1, down, sizeof(down)));
            retry();
        }
    }
    for (unsigned mode = 0; mode < 3; ++mode) {
        for (unsigned i = 1; i <= COUNT(down) - 1; ++i) {
            EXPECT(start(), 0);
            check(init, COUNT(init));
            if (mode == 2) {
                EXPECT(es8388_standby(&dev), 0);
                check(down, COUNT(down));
            }
            fail = i; second = i + 1;
            EXPECT(mode ? es8388_close(&dev) : es8388_standby(&dev), XIAOTAI_ERR_TIMEOUT);
            check(down, COUNT(down));
            retry();
        }
    }
    for (unsigned i = 0; i < 3; ++i) {
        EXPECT(start(), 0);
        check(init, COUNT(init));
        fail = i ? i : 1;
        second = fail + 1;
        EXPECT(i ? es8388_volume(&dev, 100) : es8388_dac_mute(&dev, false), XIAOTAI_ERR_TIMEOUT);
        assert(dev.attenuation == 96 && used == fail + COUNT(down));
        assert(!memcmp(trace + fail, down, sizeof(down)));
        retry();
    }
}

int main(void)
{
    invalid();
    lifecycle();
    failures();
    return 0;
}
