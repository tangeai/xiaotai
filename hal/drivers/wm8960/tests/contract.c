// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../wm8960.h"
#include "xiaotai/port/os.h"

#define EXPECT(call, expected) do { int result = (call); assert(result == (expected)); } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

struct xiaotai_i2c { int unused; };
static xiaotai_i2c_t bus;
static wm8960_t dev;
static const wm8960_config_t config = {0x1a, 12288000, 16000, 16, WM8960_BOTH};
static unsigned count, fail_at, later_error, elapsed;
static uint16_t words[80];

void xiaotai_delay_ms(uint32_t ms)
{
    elapsed += ms;
}

static int unused_open(uint32_t id, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)id; (void)hz; (void)out;
    assert(0);
    return XIAOTAI_FAIL;
}

static int unused_close(xiaotai_i2c_t *b)
{
    (void)b;
    assert(0);
    return XIAOTAI_FAIL;
}

static int transfer(xiaotai_i2c_t *b, uint32_t address, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t len, uint32_t timeout)
{
    assert(b == &bus && address == 0x1a && tx && n == 2 && !rx && !len && timeout == 100);
    assert(count < COUNT(words) && (tx[0] >> 1) < 56);
    if ((tx[0] >> 1) == 49) assert((tx[0] & 1) == 0); /* R49 D8 is reserved. */
    words[count++] = (uint16_t)((tx[0] << 8) | tx[1]);
    EXPECT(wm8960_close(&dev), XIAOTAI_ERR_BUSY);
    if (count == fail_at) return XIAOTAI_ERR_TIMEOUT;
    return count == later_error ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static xiaotai_i2c_ops_t ops = {unused_open, transfer, unused_close};
static xiaotai_chip_cap_t cap = {
    .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = 1,
    .limit = 2, .ops_size = sizeof(ops), .ops = &ops
};
static const xiaotai_chip_cap_t *provider = &cap;

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return provider;
}

static int start(void)
{
    return wm8960_driver.open(&dev, query, &bus, &config);
}

static void invalid(void)
{
    const int arg = XIAOTAI_ERR_INVALID_ARG;
    EXPECT(wm8960_driver.open(NULL, query, &bus, &config), arg);
    EXPECT(wm8960_driver.open(&dev, NULL, &bus, &config), arg);
    EXPECT(wm8960_driver.open(&dev, query, NULL, &config), arg);
    EXPECT(wm8960_driver.open(&dev, query, &bus, NULL), arg);
    EXPECT(wm8960_close(NULL), arg);
    EXPECT(wm8960_mute(NULL, true), arg);
    EXPECT(wm8960_volume(NULL, 50), arg);
    EXPECT(wm8960_standby(NULL), arg);
    EXPECT(wm8960_wake(NULL), arg);
    wm8960_config_t c;
#define BAD(field, value) do { c = config; c.field = (value); \
    EXPECT(wm8960_driver.open(&dev, query, &bus, &c), arg); } while (0)
    BAD(address, 0x34);
    BAD(address, 0x1b);
    BAD(mclk_hz, 0);
    BAD(rate_hz, 44100);
    BAD(bits, 12);
    BAD(bits, 17);
    BAD(output, 0);
    BAD(output, 4);
    BAD(output, (wm8960_output_t)-1);
#undef BAD
    const xiaotai_chip_cap_t valid = cap;
    const xiaotai_i2c_ops_t callbacks = ops;
#define MISSING(change) do { change; EXPECT(start(), XIAOTAI_ERR_NOT_SUPPORTED); \
    provider = &cap; cap = valid; ops = callbacks; } while (0)
    MISSING(provider = NULL);
    MISSING(cap.struct_size--);
    MISSING(cap.id = XIAOTAI_CHIP_SPI);
    MISSING(cap.major++);
    MISSING(cap.limit--);
    MISSING(cap.ops_size--);
    MISSING(cap.ops = NULL);
    MISSING(ops.open = NULL);
    MISSING(ops.transfer = NULL);
    MISSING(ops.close = NULL);
#undef MISSING
    assert(!count && dev.state == WM8960_CLOSED && !dev.bus);
}

static void blocked(void)
{
    unsigned before = count;
    EXPECT(wm8960_volume(&dev, 1), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(wm8960_mute(&dev, false), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(wm8960_standby(&dev), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(wm8960_wake(&dev), XIAOTAI_ERR_INVALID_STATE);
    assert(count == before);
}

/* Wire words, not register/value pairs: exercise D8 on both data and clocks. */
static const uint16_t startup[] = {
    0x1e00, 0x08d8, 0x11c0, 0x0e02, 0x0c08,
    0x389c, 0x3380, 0x33c0, 0x32c0, 0x3808,
    0x4108, 0x4308, 0x0017, 0x0317, 0x4550, 0x4b50,
    0x0479, 0x0779, 0x5079, 0x5379,
    0x32fe, 0x5e3c, 0x35f8, 0x62f7
};

static void lifecycle(void)
{
    EXPECT(start(), 0);
    assert(dev.state == WM8960_ACTIVE && count == COUNT(startup) && elapsed >= 100);
    assert(!memcmp(words, startup, sizeof(startup)));
    for (unsigned i = 0; i < count; ++i) {
        unsigned reg = words[i] >> 9;
        if (reg != 25 && reg != 28) assert(dev.shadow[reg] == (words[i] & 511));
    }
    assert(dev.shadow[25] == 0xfe && dev.shadow[28] == 8);
    assert(dev.shadow[5] == 8 && dev.shadow[55] == 0xe9);
    EXPECT(start(), XIAOTAI_ERR_BUSY);
    EXPECT(wm8960_wake(&dev), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(wm8960_volume(&dev, -1), XIAOTAI_ERR_INVALID_ARG);
    EXPECT(wm8960_volume(&dev, 101), XIAOTAI_ERR_INVALID_ARG);
    assert(count == COUNT(startup));
    for (int v = 0; v <= 100; ++v) {
        count = 0;
        EXPECT(wm8960_volume(&dev, v), 0);
        unsigned code = (255 * v + 50) / 100;
        assert(count == 2 && words[0] == 0x1400 + code && words[1] == 0x1700 + code);
        assert(dev.shadow[10] == code && dev.shadow[11] == 256 + code && dev.shadow[5] == 8);
    }
    EXPECT(wm8960_mute(&dev, false), 0);
    assert(dev.shadow[5] == 0);
    EXPECT(wm8960_mute(&dev, true), 0);
    assert(dev.shadow[5] == 8);
    EXPECT(wm8960_mute(&dev, false), 0);
    EXPECT(wm8960_volume(&dev, 50), 0);
    EXPECT(wm8960_standby(&dev), 0);
    assert(dev.state == WM8960_STANDBY && dev.shadow[25] == 0x140 && dev.shadow[5] == 8);
    assert(!dev.shadow[26] && !dev.shadow[47] && dev.shadow[49] == 0x37);
    EXPECT(wm8960_volume(&dev, 100), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(wm8960_mute(&dev, false), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(wm8960_standby(&dev), XIAOTAI_ERR_INVALID_STATE);
    EXPECT(wm8960_wake(&dev), 0);
    assert(!dev.shadow[5] && dev.shadow[10] == 128 && dev.shadow[11] == 384);
    assert(dev.shadow[26] == 0x1f8 && dev.shadow[49] == 0x0f7);
    EXPECT(wm8960_close(&dev), 0);
    assert(!dev.bus && !dev.ops && dev.state == WM8960_CLOSED);
    blocked();
}

static void recover(void)
{
    assert(dev.state == WM8960_CLOSE_ONLY && dev.bus == &bus);
    blocked();
    EXPECT(start(), XIAOTAI_ERR_BUSY);
    count = fail_at = later_error = 0;
    EXPECT(wm8960_close(&dev), 0);
    unsigned n = count;
    EXPECT(wm8960_close(&dev), 0);
    assert(count == n && !dev.bus && dev.state == WM8960_CLOSED);
}

static void faults(void)
{
    for (unsigned i = 1; i <= COUNT(startup); ++i) {
        count = 0;
        fail_at = i;
        later_error = i + 1;
        EXPECT(start(), XIAOTAI_ERR_TIMEOUT);
        assert(count > i && words[i - 1] == startup[i - 1]);
        recover();
    }
    for (unsigned i = 1; i <= 6; ++i) {
        count = 0;
        EXPECT(start(), 0);
        count = 0;
        fail_at = i;
        later_error = i + 1;
        EXPECT(wm8960_close(&dev), XIAOTAI_ERR_TIMEOUT);
        assert(count == 6);
        recover();
    }
    for (unsigned i = 1; i <= 5; ++i) {
        count = 0;
        EXPECT(start(), 0);
        if (i == 5) EXPECT(wm8960_standby(&dev), 0);
        fail_at = count + (i == 2 ? 2 : 1);
        if (i <= 2) {
            EXPECT(wm8960_volume(&dev, 0), XIAOTAI_ERR_TIMEOUT);
            assert(dev.shadow[10] == (i == 1 ? 255 : 0) && dev.shadow[11] == 255);
        } else if (i == 3) {
            EXPECT(wm8960_mute(&dev, false), XIAOTAI_ERR_TIMEOUT);
            assert(dev.shadow[5] == 8 && dev.muted);
        } else if (i == 4) {
            EXPECT(wm8960_standby(&dev), XIAOTAI_ERR_TIMEOUT);
        } else {
            EXPECT(wm8960_wake(&dev), XIAOTAI_ERR_TIMEOUT);
        }
        recover();
    }
}

int main(void)
{
    assert(!strcmp(wm8960_driver.model, "WM8960"));
    invalid();
    blocked();
    lifecycle();
    faults();
    for (unsigned i = 0; i < 100; ++i) {
        wm8960_config_t c = config;
        c.rate_hz = i % 2 ? 8000 : 48000;
        c.output = i % 2 ? WM8960_HEADPHONES : WM8960_SPEAKERS;
        c.bits = i % 4 == 3 ? 32 : 16 + 4 * (i % 4);
        count = 0;
        EXPECT(wm8960_driver.open(&dev, query, &bus, &c), 0);
        assert(dev.shadow[4] == (i % 2 ? 0x1b0 : 0) && dev.shadow[7] == 2 + 4 * (i % 4));
        assert(dev.shadow[26] == (i % 2 ? 0x1e0 : 0x198));
        assert(dev.shadow[49] == (i % 2 ? 0x37 : 0x0f7));
        assert(dev.shadow[10] == 255 && dev.shadow[11] == 255);
        EXPECT(wm8960_standby(&dev), 0);
        EXPECT(wm8960_close(&dev), 0);
    }
    return 0;
}
