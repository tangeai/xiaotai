// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../es7210.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <pthread.h>
#include <string.h>

static struct xiaotai_i2c {
    int unused;
} bus;
static es7210_t dev;
static es7210_config_t c = {0x41, 16000, 4096000, 1024000, 16, ES7210_TDM_I2S, 15, {48, 66, 0, 75}};
static int n, fail, again, trace[128];
static uint8_t r[256];
static bool reject_zero_ms, hang_io;
static uint32_t min_budget, max_budget;
// A preempted caller must not spend its timeout on another thread's mock I/O.
static _Thread_local int64_t now;
int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { now += 1000LL * ms; }
static int io(xiaotai_i2c_t *b, uint32_t a, const uint8_t *tx, uint32_t len, uint8_t *rx, uint32_t count,
              uint32_t ms)
{
    assert(b == &bus && a == c.address && len + count == 2 && count == (rx != NULL) && ms <= 500);
    assert(es7210_close(&dev, 0) == XIAOTAI_ERR_BUSY);
    if (ms < min_budget)
        min_budget = ms;
    if (ms > max_budget)
        max_budget = ms;
    if (reject_zero_ms && !ms)
        return XIAOTAI_ERR_TIMEOUT;
    if (hang_io) {
        now += 1000LL * ms;
        return XIAOTAI_ERR_TIMEOUT;
    }
    now += 1000;
    int reg = *tx;
    trace[n++ % 128] = rx ? 0x10000 + reg : 256 * reg + tx[1];
    if (rx)
        *rx = r[reg];
    else
        r[reg] = tx[1]; // NACK may follow an applied write
    return n == fail || n == again ? XIAOTAI_FAIL : 0;
}
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_i2c_ops_t ops = {.transfer = io};
    static const xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_I2C, 1, 0, 0, 0, 2, sizeof(ops), &ops};
    assert(id == cap.id);
    return &cap;
}
static int start(void) { return es7210_driver.open(&dev, query, &bus, &c, 500); }
static void *stress(void *arg)
{
    for (int i = 0; i < 10000; i++) {
        int e = es7210_mute(&dev, i % 2, 500);
        assert(!e || e == XIAOTAI_ERR_BUSY);
    }
    return arg;
}
#define BAD(field, val)                                                                                      \
    do {                                                                                                     \
        es7210_config_t saved = c;                                                                           \
        c.field = val;                                                                                       \
        assert(start() == XIAOTAI_ERR_INVALID_ARG && n == 0);                                                \
        c = saved;                                                                                           \
    } while (0)
int main(void)
{
    assert(!strcmp(es7210_driver.model, "ES7210"));
    assert(start() == XIAOTAI_ERR_NOT_FOUND);
    r[61] = r[62] = r[63] = 255;
    assert(start() == XIAOTAI_ERR_NOT_FOUND);
    r[61] = 0x72;
    r[62] = 0x11;
    assert(start() == XIAOTAI_ERR_NOT_FOUND);
    r[61] = 0x71;
    r[62] = 0x10;
    assert(start() == XIAOTAI_ERR_NOT_FOUND);
    r[61] = 0x72;
    r[63] = 0;
    n = 0;
    assert(es7210_driver.open(&dev, query, &bus, &c, 130) == XIAOTAI_ERR_TIMEOUT && !n);
    BAD(address, 0x82);
    BAD(mask, 0);
    BAD(mask, 16);
    BAD(format, 0);
    BAD(rate_hz, 48000);
    BAD(mclk_hz, 2048000);
    BAD(sclk_hz, 512000);
    BAD(bits, 24);
    for (int i = 0; i < 4; i++) {
        BAD(gain_half_db[i], -1);
        BAD(gain_half_db[i], 67);
        BAD(gain_half_db[i], 76);
    }
    assert(!start());
    int total = n;
    assert(trace[0] == 0x1003d && trace[1] == 0x1003e && trace[2] == 0x1003f);
    assert(trace[3] == 0x36 && trace[4] == 0x32 && trace[n - 2] == 0x71 && trace[n - 1] == 0x41);
    assert(now >= 128000 && r[2] == 0xc1 && r[7] == 32 && r[17] == 96 && r[18] == 2);
    assert(r[0x43] == 24 && r[0x44] == 27 && r[0x45] == 16 && r[0x46] == 30);
    assert(r[20] == 3 && r[21] == 3 && start() == XIAOTAI_ERR_BUSY);
    int invalid[] = {0, 0, 0, 1};
    assert(es7210_gain(&dev, invalid, 500) == XIAOTAI_ERR_INVALID_ARG && n == total);
    int g[] = {69, 72, 75, 0};
    for (int i = 1; i <= 4; i++) {
        fail = n + i;
        assert(es7210_gain(&dev, g, 500) == XIAOTAI_FAIL);
        assert(!memcmp(dev.cfg.gain_half_db, c.gain_half_db, sizeof g));
        assert(r[67] == 24 && r[68] == 27 && r[69] == 16 && r[70] == 30);
    }
    assert(!es7210_gain(&dev, g, 500) && r[67] == 28 && r[68] == 29 && r[69] == 30 && r[70] == 16);
    fail = n + 2;
    assert(es7210_mute(&dev, false, 500) == XIAOTAI_FAIL && r[20] == 3 && r[21] == 3);
    assert(!es7210_mute(&dev, false, 500) && !r[20] && !r[21]);
    int64_t before = xiaotai_time_us();
    pthread_t threads[4];
    for (int i = 0; i < 4; i++)
        assert(!pthread_create(&threads[i], NULL, stress, NULL));
    for (int i = 0; i < 4; i++)
        assert(!pthread_join(threads[i], NULL));
    assert(xiaotai_time_us() == before);
    fail = n + 2;
    again = n + 3;
    assert(es7210_gain(&dev, c.gain_half_db, 500) == XIAOTAI_FAIL);
    assert(es7210_mute(&dev, false, 500) == XIAOTAI_ERR_INVALID_STATE && r[1] == 127);
    fail = n + 1;
    assert(es7210_close(&dev, 500) == XIAOTAI_FAIL && dev.bus);
    assert(!es7210_close(&dev, 500) && !dev.bus && !es7210_close(&dev, 500));
    for (int i = 1; i <= total; i++) {
        n = 0;
        fail = i;
        assert(start() == XIAOTAI_FAIL);
        if (i <= 3)
            assert(n == i && !dev.bus);
        else
            assert(!dev.active && r[75] == 255 && r[76] == 255);
        assert(!es7210_close(&dev, 500));
    }
    fail = 0;
    r[63] = 0x21;
    c.address = 0x40;
    for (unsigned mask = 1; mask < 16; mask++) {
        c.mask = mask;
        assert(!start() && dev.version == 0x21);
        for (int i = 0; i < 4; i++)
            assert(!!(r[67 + i] & 16) == !!(mask & (1 << i)));
        assert(!es7210_standby(&dev, 500) && r[1] == 127 && r[64] == 192);
        assert(!es7210_close(&dev, 500));
    }
    assert(es7210_driver.open(&dev, query, &bus, &c, 140) == XIAOTAI_ERR_TIMEOUT);
    assert(!dev.active && !es7210_close(&dev, 500));
    c.format = ES7210_I2S;
    c.sclk_hz = 512000;
    c.mask = 3;
    assert(!start() && r[18] == 0 && r[76] == 255);
    assert(!es7210_close(&dev, 500));
    // Real I2C ports reject timeout_ms == 0. Isolation after deadline expiry must
    // use a single short bounded non-zero cleanup budget while retaining the bus
    // and preserving the original error.
    c.format = ES7210_TDM_I2S;
    c.sclk_hz = 1024000;
    c.mask = 15;
    reject_zero_ms = true;
    assert(!start());
    assert(!es7210_mute(&dev, false, 500) && !r[0x14] && !r[0x15] && !r[0x4b] && !r[0x4c]);
    min_budget = UINT32_MAX;
    max_budget = 0;
    assert(es7210_gain(&dev, g, 2) == XIAOTAI_ERR_TIMEOUT && !dev.active && dev.bus);
    assert(min_budget > 0 && max_budget <= 10);
    assert(r[0x14] == 3 && r[0x15] == 3 && r[0x12] == 0x30 && r[0] == 0x32 &&
           r[0x4b] == 255 && r[0x4c] == 255 && r[0x40] == 0xc0 && r[1] == 0x7f);
    assert(es7210_mute(&dev, false, 500) == XIAOTAI_ERR_INVALID_STATE);
    assert(!es7210_close(&dev, 500) && !dev.bus);
    assert(!start());
    assert(!es7210_mute(&dev, false, 500) && !r[0x14] && !r[0x15] && !r[0x4b] && !r[0x4c]);
    min_budget = UINT32_MAX;
    max_budget = 0;
    assert(es7210_close(&dev, 2) == XIAOTAI_ERR_TIMEOUT && !dev.active && dev.bus);
    assert(min_budget > 0 && max_budget <= 10);
    assert(r[0x14] == 3 && r[0x15] == 3 && r[0x12] == 0x30 && r[0] == 0x32 &&
           r[0x4b] == 255 && r[0x4c] == 255 && r[0x40] == 0xc0 && r[1] == 0x7f);
    assert(!es7210_close(&dev, 500) && !dev.bus);
    assert(!start());
    assert(!es7210_mute(&dev, false, 500) && !r[0x14] && !r[0x15] && !r[0x4b] && !r[0x4c]);
    min_budget = UINT32_MAX;
    max_budget = 0;
    assert(es7210_gain(&dev, g, 0) == XIAOTAI_ERR_TIMEOUT && !dev.active && dev.bus);
    assert(max_budget == 10);
    assert(r[0x14] == 3 && r[0x15] == 3 && r[0x12] == 0x30 && r[0] == 0x32 &&
           r[0x4b] == 255 && r[0x4c] == 255 && r[0x40] == 0xc0 && r[1] == 0x7f);
    assert(!es7210_close(&dev, 500) && !dev.bus);
    assert(!start());
    hang_io = true;
    int64_t t0 = now;
    assert(es7210_close(&dev, 2) == XIAOTAI_ERR_TIMEOUT && !dev.active && dev.bus);
    assert(now - t0 == 12000LL);
    hang_io = false;
    assert(!es7210_close(&dev, 500) && !dev.bus);
    reject_zero_ms = false;
    return 0;
}
