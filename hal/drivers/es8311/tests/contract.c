// SPDX-License-Identifier: MIT
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../es8311.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <pthread.h>
#include <stdlib.h>
static es8311_t chip;
static struct xiaotai_i2c {
    int unused;
} bus;
static struct xiaotai_gpio {
    int unused;
} pin;
static uint8_t regs[256];
static int n, fail, level, trace[128];
static bool after, count_only, reject_zero_ms;
// A descheduled caller must not spend its mock deadline on another thread's I/O.
static _Thread_local int64_t now;
static uint32_t budget, pa_budget;

// Driver callbacks are serialized by chip.busy. Change mode only outside worker lifetimes.
static void record(int event)
{
    if (!count_only) {
        if ((size_t)n >= sizeof(trace) / sizeof(trace[0])) abort();
        trace[n] = event;
    }
    n++;
}

int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms)
{
    now += 1000LL * ms;
    record(0x20000 + ms);
}

static es8311_config_t cfg = {0x18,        16000, 4096000, 16,   ES8311_PHILIPS,
                              ES8311_BOTH, 10,    120,     &pin, false};
static int io(xiaotai_i2c_t *b, uint32_t a, const uint8_t *tx, uint32_t len, uint8_t *rx,
              uint32_t count, uint32_t ms)
{
    assert(b == &bus && a == cfg.address && len + count == 2 && count == (rx != NULL) && ms <= 500);
    assert(es8311_close(&chip, 1) == XIAOTAI_ERR_BUSY);
    budget = ms;
    if (reject_zero_ms && !ms) return XIAOTAI_ERR_TIMEOUT;
    now += 1000;
    int r = tx[0];
    record(rx ? 0x10000 + r : r * 256 + tx[1]);
    if (n != fail || after) {
        if (rx)
            *rx = regs[r];
        else
            regs[r] = tx[1];
    }
    return n == fail ? XIAOTAI_FAIL : 0;
}

static int pa(xiaotai_gpio_t *g, uint32_t v, uint32_t ms)
{
    assert(g == &pin && v < 2 && ms <= 500);
    pa_budget = ms;
    if (reject_zero_ms && !ms) return XIAOTAI_ERR_TIMEOUT;
    if (v != cfg.active_low) assert((regs[0x31] & 96) == 96);
    record(0x30000 + v);
    if (n != fail || after) level = v;
    return n == fail ? XIAOTAI_FAIL : 0;
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_i2c_ops_t i = {.transfer = io};
    static const xiaotai_gpio_ops_t g = {.write = pa};
    static const xiaotai_chip_cap_t caps[] = {
        {sizeof(*caps), 16, 1, 0, 0, 0, 2, sizeof(i), &i},
        {sizeof(*caps), 18, 1, 0, 0, XIAOTAI_GPIO_VIRTUAL, 8, sizeof(g), &g}};
    return &caps[id == 18];
}

static int start(void)
{
    n = 0;
    return es8311_driver.open(&chip, query, &bus, &cfg, 500);
}

static void stop(void)
{
    n = fail = 0;
    assert(!es8311_close(&chip, 500));
    assert(!es8311_close(&chip, 500));
}

static void *stress(void *arg)
{
    for (int i = 0; i < 10000; i++) {
        int e;
        do {
            e = es8311_volume(&chip, *(int *)arg, 500);
        } while (e == XIAOTAI_ERR_BUSY);
        assert(!e);
    }
    return NULL;
}
int main(void)
{
    assert(start() == XIAOTAI_ERR_NOT_FOUND);
    assert(n == 1);
    regs[253] = 0x83;
    assert(start() == XIAOTAI_ERR_NOT_FOUND && n == 2);
    regs[254] = 0x11;
#define BAD(field, val)                                                                                \
    do {                                                                                               \
        uint32_t old = cfg.field;                                                                      \
        cfg.field = val;                                                                               \
        assert(start() == XIAOTAI_ERR_INVALID_ARG && !n);                                              \
        cfg.field = old;                                                                               \
    } while (0)
    BAD(address, 0x17);
    BAD(address, 0x1a);
    BAD(rate_hz, 0);
    BAD(rate_hz, 48000);
    BAD(external_mclk_hz, 4095999);
    BAD(external_mclk_hz, 4096001);
    BAD(bits, 24);
    BAD(format, 0);
    BAD(mode, 2);
    BAD(settle_ms, 0);
    BAD(pa_enable_ms, UINT32_MAX);
    regs[0x31] = 0x81;
    regs[0x16] = 0xc0;
    assert(!start());
    // High word: 0 register/value, 1 read, 2 delay, 3 GPIO level.
    const int init[] = {0x100fd, 0x100fe, 0x30000, 0x001f, 0x20005, 0x013f,  0x10002, 0x0200,
                        0x10003, 0x0310,  0x10004, 0x0420, 0x0500,  0x10006, 0x0600,  0x10007,
                        0x0700,  0x090c,  0x1000a, 0x0a4c, 0x10031, 0x31e1,  0x3200,  0x10014,
                        0x141a,  0x10016, 0x16e0,  0x17bf, 0x1000e, 0x0e00,  0x10012, 0x1200,
                        0x10013, 0x1310,  0x0d01,  0x0084, 0x4458, 0x2000a, 0x0d02};
    int steps = n;
    assert(n == (int)(sizeof(init) / sizeof(int)));
    for (int i = 0; i < n; i++)
        assert(trace[i] == init[i]);
    assert(start() == XIAOTAI_ERR_BUSY);
    assert(es8311_gain(&chip, 25, 500) == XIAOTAI_ERR_INVALID_ARG);
    assert(es8311_gain(&chip, 48, 500) == XIAOTAI_ERR_INVALID_ARG);
    assert(!es8311_gain(&chip, 36, 0) && budget == 0 && regs[22] == 0xe6);
    assert(!es8311_gain(&chip, 42, 500) && regs[22] == 0xe7);
    assert(!es8311_adc_mute(&chip, false, 500) && regs[10] == 12);
    assert(!es8311_adc_mute(&chip, true, 500) && regs[10] == 76);
    assert(es8311_volume(&chip, -192, 500) == XIAOTAI_ERR_INVALID_ARG);
    assert(es8311_volume(&chip, 65, 500) == XIAOTAI_ERR_INVALID_ARG);
    assert(!es8311_volume(&chip, 64, 500) && regs[50] == 255);
    assert(!es8311_volume(&chip, 0, 500) && regs[50] == 191);
    n = 0;
    assert(!es8311_dac_mute(&chip, false, 500) && level == 1 && regs[49] == 129);
    assert(trace[0] == 0x30001 && trace[1] == 0x20078 && trace[2] == 0x10031 && trace[3] == 0x3181);
    assert(!es8311_dac_mute(&chip, false, 500) && n == 4);
    assert(!es8311_dac_mute(&chip, true, 500) && !level && trace[5] == 0x31e1 && trace[6] == 0x30000);
    stop();
    const int down[] = {0x10031, 0x31e1, 0x30000, 0x1000a, 0x0a4c, 0x1000e,
                        0x0e68, 0x10012, 0x1202, 0x0dfc, 0x001f, 0x0100};
    assert(n == (int)(sizeof(down) / sizeof(int)));
    for (int i = 0; i < n; i++)
        assert(trace[i] == down[i]);
    assert(regs[0] == 31 && !regs[1] && regs[13] == 252);
    for (int k = 0; k < 2; k++) {
        after = k;
        for (int j = 1; j <= (int)(sizeof(down) / sizeof(int)); j++) {
            assert(!start());
            assert(!es8311_dac_mute(&chip, false, 500));
            n = 0;
            fail = j;
            assert(es8311_close(&chip, 500) == XIAOTAI_FAIL);
            assert(es8311_dac_mute(&chip, false, 500) == XIAOTAI_ERR_INVALID_STATE);
            stop();
            assert(!level);
        }
        for (int j = 1; j <= steps; j++) {
            if (init[j - 1] >> 16 == 2) continue;
            fail = j;
            assert(start() == XIAOTAI_FAIL);
            stop();
            assert(!level);
        }
        for (int j = 1; j <= 4; j++) {
            if (j == 2) continue;
            assert(!start());
            n = 0;
            fail = j;
            assert(es8311_dac_mute(&chip, false, 500) == XIAOTAI_FAIL);
            assert(es8311_volume(&chip, 0, 500) == XIAOTAI_ERR_INVALID_STATE);
            stop();
            assert(!level);
        }
    }
    assert(!start());
    n = 0;
    assert(es8311_dac_mute(&chip, false, 120) == XIAOTAI_ERR_TIMEOUT && !n);
    assert(!es8311_dac_mute(&chip, false, 500) && budget == 379);
    assert(es8311_gain(&chip, 24, 2) == XIAOTAI_ERR_TIMEOUT);
    assert(!level && regs[22] == 0xe4);
    assert(es8311_gain(&chip, 0, 500) == XIAOTAI_ERR_INVALID_STATE);
    stop();
    // Real I2C/virtual-GPIO ports reject timeout_ms == 0. Rollback after deadline
    // expiry or short remaining budget must still use a bounded non-zero budget.
    reject_zero_ms = true;
    assert(!start());
    assert(!es8311_dac_mute(&chip, false, 500) && level == 1 && !(regs[0x31] & 0x60));
    pa_budget = budget = 0;
    assert(es8311_gain(&chip, 24, 2) == XIAOTAI_ERR_TIMEOUT);
    assert(!level && (regs[0x31] & 0x60) == 0x60);
    assert(pa_budget > 0 && pa_budget <= 10 && budget > 0 && budget <= 10);
    assert(es8311_gain(&chip, 0, 500) == XIAOTAI_ERR_INVALID_STATE);
    stop();
    assert(!start());
    assert(!es8311_dac_mute(&chip, false, 500) && level == 1 && !(regs[0x31] & 0x60));
    n = 0;
    fail = 1;
    pa_budget = budget = 0;
    assert(es8311_gain(&chip, 18, 2) == XIAOTAI_FAIL);
    assert(!level && (regs[0x31] & 0x60) == 0x60);
    assert(pa_budget > 0 && pa_budget <= 10 && budget > 0 && budget <= 10);
    assert(es8311_volume(&chip, 0, 500) == XIAOTAI_ERR_INVALID_STATE);
    stop();
    assert(!start());
    assert(!es8311_dac_mute(&chip, false, 500) && level == 1 && !(regs[0x31] & 0x60));
    pa_budget = budget = 0;
    assert(es8311_volume(&chip, 0, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(!level && (regs[0x31] & 0x60) == 0x60);
    assert(pa_budget > 0 && pa_budget <= 10 && budget > 0 && budget <= 10);
    assert(es8311_volume(&chip, 0, 500) == XIAOTAI_ERR_INVALID_STATE);
    stop();
    reject_zero_ms = false;
    assert(!start());
    n = 0;
    count_only = true;
    // Exercise fault cleanup after more events than the trace can hold.
    for (size_t i = 0; i < sizeof(trace) / sizeof(trace[0]); i++)
        assert(!es8311_volume(&chip, 0, 500));
    fail = n + 1;
    assert(es8311_volume(&chip, 64, 500) == XIAOTAI_FAIL);
    assert(n == fail + 3 && !level && trace[0] == init[0]);
    count_only = false;
    stop();
    assert(n == (int)(sizeof(down) / sizeof(int)));
    for (int i = 0; i < n; i++)
        assert(trace[i] == down[i]);
    assert(!start());
    n = 0;
    count_only = true;
    pthread_t workers[2];
    int values[] = {-191, 64};
    for (int i = 0; i < 2; i++)
        assert(!pthread_create(&workers[i], NULL, stress, &values[i]));
    for (int i = 0; i < 2; i++)
        assert(!pthread_join(workers[i], NULL));
    count_only = false;
    assert(n == 20000);
    stop();
    cfg.address = 25;
    cfg.active_low = true;
    regs[0x44] = 0;
    cfg.mode = ES8311_DAC;
    assert(!start() && level && regs[1] == 0x35 && (regs[7] & 16));
    assert(!regs[0x44]);
    assert(es8311_gain(&chip, 0, 500) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!es8311_dac_mute(&chip, false, 500) && !level);
    n = 0;
    fail = 3;
    assert(es8311_close(&chip, 500) == XIAOTAI_FAIL);
    stop();
    assert(level);
    cfg.pa = NULL;
    assert(!start());
    n = 0;
    assert(!es8311_dac_mute(&chip, false, 500) && n == 2);
    stop();
    assert(es8311_driver.open(&chip, query, &bus, &cfg, 3) == XIAOTAI_ERR_TIMEOUT);
    stop();
    return 0;
}
