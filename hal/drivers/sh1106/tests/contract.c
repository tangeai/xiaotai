// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../sh1106.h"

struct xiaotai_i2c { int unused; };
static xiaotai_i2c_t bus;
static sh1106_t panel;
static sh1106_config_t cfg = SH1106_CONFIG_DEFAULT;
static xiaotai_chip_cap_t cap;
static xiaotai_i2c_ops_t ops;
static bool absent;
static unsigned calls, fail_at, second_error;
static struct {
    uint32_t n;
    uint8_t bytes[129];
} log_tx[512];

#define CHECK(expr, expected) do { int result = (expr); assert(result == (expected)); } while (0)
#define ARG XIAOTAI_ERR_INVALID_ARG
#define STATE XIAOTAI_ERR_INVALID_STATE
#define UNSUP XIAOTAI_ERR_NOT_SUPPORTED
#define TIMEOUT XIAOTAI_ERR_TIMEOUT

static int unused_open(uint32_t id, uint32_t hz, xiaotai_i2c_t **out)
{
    (void)id;
    (void)hz;
    (void)out;
    assert(false);
    return XIAOTAI_FAIL;
}

static int unused_close(xiaotai_i2c_t *handle)
{
    (void)handle;
    assert(false);
    return XIAOTAI_FAIL;
}

static int transfer(xiaotai_i2c_t *handle, uint32_t address, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t count, uint32_t ms)
{
    assert(handle == &bus && address == cfg.address && !rx && !count && ms == 37);
    assert(tx && n >= 2 && n <= cap.limit && n <= 129 && calls < 512);
    CHECK(sh1106_close(&panel, 37), XIAOTAI_ERR_BUSY);
    log_tx[calls].n = n;
    memcpy(log_tx[calls].bytes, tx, n);
    calls++;
    return calls == fail_at ? TIMEOUT : calls == second_error ? XIAOTAI_FAIL : 0;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_I2C);
    return absent ? NULL : &cap;
}

static int start(void)
{
    return sh1106_driver.open(&panel, query, &bus, &cfg, 37);
}

static void defaults(void)
{
    cfg = (sh1106_config_t)SH1106_CONFIG_DEFAULT;
    ops = (xiaotai_i2c_ops_t){unused_open, transfer, unused_close};
    cap = (xiaotai_chip_cap_t){.struct_size = sizeof cap, .id = XIAOTAI_CHIP_I2C, .major = 1,
                              .limit = 129, .ops_size = sizeof ops, .ops = &ops};
    calls = fail_at = second_error = 0;
}

static void invalid(void)
{
    defaults();
    assert(strcmp(sh1106_driver.model, "SH1106") == 0);
    CHECK(sh1106_driver.open(NULL, query, &bus, &cfg, 37), ARG);
    CHECK(sh1106_driver.open(&panel, NULL, &bus, &cfg, 37), ARG);
    CHECK(sh1106_driver.open(&panel, query, NULL, &cfg, 37), ARG);
    CHECK(sh1106_driver.open(&panel, query, &bus, NULL, 37), ARG);
    CHECK(sh1106_close(NULL, 37), ARG);
    CHECK(sh1106_power(NULL, true, 37), ARG);
    CHECK(sh1106_invert(NULL, false, 37), ARG);
    CHECK(sh1106_contrast(NULL, 1, 37), ARG);
    CHECK(sh1106_pages(NULL, 0, NULL, 128, 37), ARG);
    CHECK(sh1106_power(&panel, true, 37), STATE);
    cfg.address = 0x78;
    CHECK(start(), ARG);
    cfg.address = 0x13c;
    CHECK(start(), ARG);
    cfg.address = 0x3d;
    cfg.col = 5;
    CHECK(start(), ARG);
    cfg.col = UINT32_MAX;
    CHECK(start(), ARG);
    defaults();
    absent = true;
    CHECK(start(), UNSUP);
    absent = false;
#define REJECT(field, value) do { field = value; CHECK(start(), UNSUP); \
    assert(!calls && panel.state == SH1106_CLOSED); defaults(); } while (0)
    REJECT(cap.struct_size, sizeof cap - 1);
    REJECT(cap.id, XIAOTAI_CHIP_SPI);
    REJECT(cap.major, 2);
    REJECT(cap.limit, 0);
    REJECT(cap.limit, 3);
    REJECT(cap.ops_size, sizeof ops - 1);
    REJECT(cap.ops, NULL);
    REJECT(ops.open, NULL);
    REJECT(ops.transfer, NULL);
    REJECT(ops.close, NULL);
#undef REJECT
}

static void packet(unsigned i, const uint8_t *expected, size_t n)
{
    assert(i < calls && log_tx[i].n == n && !memcmp(log_tx[i].bytes, expected, n));
}
#define PACKET(i, ...) packet(i, (const uint8_t[]){__VA_ARGS__}, sizeof((uint8_t[]){__VA_ARGS__}))

static void frame(unsigned base, const uint8_t *data)
{
    for (unsigned p = 0; p < 8; p++) {
        unsigned i = base + 2 * p;
        PACKET(i, 0, 0xb0 + p, 2, 0x10);
        uint8_t expected[129] = {0x40};
        if (data)
            memcpy(expected + 1, data + p * 128, 128);
        packet(i + 1, expected, sizeof expected);
    }
}

static uint8_t pixels[1024];

static void normal(void)
{
    defaults();
    CHECK(start(), 0);
    assert(panel.state == SH1106_ACTIVE && calls == 29 && cfg.address == 0x3c);
    PACKET(0, 0, 0xae);
    PACKET(1, 0, 0xd5, 0x80);
    PACKET(2, 0, 0xa8, 0x3f);
    PACKET(3, 0, 0xd3, 0);
    PACKET(4, 0, 0x40);
    PACKET(5, 0, 0xad, 0x8b);
    PACKET(6, 0, 0xa0);
    PACKET(7, 0, 0xc0);
    PACKET(8, 0, 0xda, 0x12);
    PACKET(9, 0, 0x81, 0x80);
    PACKET(10, 0, 0xa4);
    PACKET(11, 0, 0xa6);
    frame(12, NULL);
    PACKET(28, 0, 0xaf);
    calls = 0;
    CHECK(start(), STATE);
    CHECK(sh1106_pages(&panel, 0, NULL, 128, 37), ARG);
    CHECK(sh1106_pages(&panel, 8, pixels, 128, 37), ARG);
    CHECK(sh1106_pages(&panel, UINT32_MAX, pixels, 128, 37), ARG);
    CHECK(sh1106_pages(&panel, 7, pixels, 256, 37), ARG);
    CHECK(sh1106_pages(&panel, 0, pixels, 0, 37), ARG);
    CHECK(sh1106_pages(&panel, 0, pixels, 129, 37), ARG);
    CHECK(sh1106_pages(&panel, 0, pixels, SIZE_MAX, 37), ARG);
    CHECK(sh1106_pages(&panel, 0, pixels, 1152, 37), ARG);
    assert(!calls);
    for (unsigned i = 0; i < sizeof pixels; i++)
        pixels[i] = (uint8_t)(i ^ (i >> 7));
    CHECK(sh1106_pages(&panel, 0, pixels, sizeof pixels, 37), 0);
    frame(0, pixels);
    CHECK(sh1106_contrast(&panel, 255, 37), 0);
    CHECK(sh1106_invert(&panel, true, 37), 0);
    CHECK(sh1106_invert(&panel, false, 37), 0);
    CHECK(sh1106_power(&panel, false, 37), 0);
    CHECK(sh1106_power(&panel, false, 37), 0);
    PACKET(16, 0, 0x81, 255);
    PACKET(17, 0, 0xa7);
    PACKET(18, 0, 0xa6);
    PACKET(19, 0, 0xae);
    assert(panel.state == SH1106_SLEEP);
    CHECK(sh1106_pages(&panel, 0, pixels, 128, 37), STATE);
    CHECK(sh1106_invert(&panel, true, 37), STATE);
    CHECK(sh1106_contrast(&panel, 0, 37), STATE);
    CHECK(sh1106_power(&panel, true, 37), 0);
    PACKET(20, 0, 0xaf);
    CHECK(sh1106_close(&panel, 37), 0);
    PACKET(21, 0, 0xae);
    CHECK(sh1106_close(&panel, 37), 0);
    assert(calls == 22 && panel.state == SH1106_CLOSED);
}

static void alternate(void)
{
    defaults();
    cfg.address = 0x3d;
    cfg.col = 4;
    cfg.mirror_x = cfg.mirror_y = cfg.invert = true;
    cfg.contrast = 0;
    cap.limit = 4;
    CHECK(start(), 0);
    PACKET(6, 0, 0xa1);
    PACKET(7, 0, 0xc8);
    PACKET(9, 0, 0x81, 0);
    PACKET(11, 0, 0xa7);
    calls = 0;
    CHECK(sh1106_pages(&panel, 7, pixels, 128, 37), 0);
    PACKET(0, 0, 0xb7, 4, 0x10);
    for (unsigned i = 0; i < 42; i++)
        PACKET(i + 1, 0x40, pixels[3*i], pixels[3*i+1], pixels[3*i+2]);
    PACKET(43, 0x40, pixels[126], pixels[127]);
    CHECK(sh1106_power(&panel, false, 37), 0);
    CHECK(sh1106_close(&panel, 37), 0);
    CHECK(sh1106_close(&panel, 37), 0);
    assert(calls == 45 && panel.state == SH1106_CLOSED);
}

static void retry_close(void)
{
    assert(panel.state == SH1106_CLOSE_ONLY);
    unsigned n = calls;
    CHECK(start(), STATE);
    CHECK(sh1106_power(&panel, true, 37), STATE);
    CHECK(sh1106_pages(&panel, 0, pixels, 128, 37), STATE);
    CHECK(sh1106_contrast(&panel, 0, 37), STATE);
    CHECK(sh1106_invert(&panel, false, 37), STATE);
    assert(calls == n);
    CHECK(sh1106_close(&panel, 37), 0);
    PACKET(n, 0, 0xe3, 0xae);
    CHECK(sh1106_close(&panel, 37), 0);
    assert(calls == n + 1 && panel.state == SH1106_CLOSED);
}

static void failures(void)
{
    for (unsigned i = 1; i <= 29; i++) {
        defaults();
        fail_at = i;
        second_error = i + 1;
        CHECK(start(), TIMEOUT);
        assert(calls == i + 1);
        retry_close();
        defaults();
        fail_at = i;
        CHECK(start(), TIMEOUT);
        assert(panel.state == SH1106_CLOSED && calls == i + 1);
    }
    defaults();
    cfg.col = 0;
    CHECK(start(), 0);
    calls = 0;
    fail_at = 4;
    CHECK(sh1106_pages(&panel, 3, pixels, 384, 37), TIMEOUT);
    assert(calls == 4 && panel.state == SH1106_ACTIVE);
    CHECK(sh1106_pages(&panel, 3, pixels, 384, 37), 0);
    PACKET(4, 0, 0xb3, 0, 0x10);
    fail_at = calls + 1;
    CHECK(sh1106_close(&panel, 37), TIMEOUT);
    retry_close();
    defaults();
    CHECK(start(), 0);
    fail_at = calls + 1;
    CHECK(sh1106_power(&panel, false, 37), TIMEOUT);
    retry_close();
    CHECK(start(), 0);
    CHECK(sh1106_power(&panel, false, 37), 0);
    fail_at = calls + 1;
    CHECK(sh1106_power(&panel, true, 37), TIMEOUT);
    retry_close();
    CHECK(start(), 0);
    fail_at = calls + 1;
    CHECK(sh1106_contrast(&panel, 1, 37), TIMEOUT);
    retry_close();
}

int main(void)
{
    invalid();
    normal();
    alternate();
    failures();
    return 0;
}
