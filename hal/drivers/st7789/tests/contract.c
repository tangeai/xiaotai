// SPDX-License-Identifier: MIT
#include "../st7789.h"
#include "../../pca9557/pca9557.h"
#include "bus_host.h"
#include "xiaotai/port/os.h"
#include <pthread.h>
#include <string.h>
#undef NDEBUG
#include <assert.h>

static st7789_t d;
static unsigned handles[4];
static xiaotai_spi_t *const bus = (void *)&handles[0];
static st7789_config_t cfg = {.dc = (void *)&handles[1],
                              .reset = (void *)&handles[2],
                              .light = (void *)&handles[3],
                              .active_low = true,
                              .width = 240,
                              .height = 320,
                              .swap_xy = true,
                              .mirror_x = true,
                              .invert = true};
// Trace tags: 0x0 command, 0x1 data, 0x2 DC, 0x3 RESX, 0x4 light (high byte).
static unsigned calls, fail_at, dc, n, trace[64];
static unsigned stall_at, reset_writes, light_zero_timeouts;
static uint32_t reset_stall_ms, spi_stall_ms, last_reset_ms, last_light_ms;
static int reset_level = -1;
static bool allow_light, reject_zero_light_ms;
static int64_t stamp[64];
static int event(unsigned code)
{
    assert(n < 64);
    stamp[n] = xiaotai_time_us();
    trace[n++] = code;
    assert(st7789_close(&d, 0) == XIAOTAI_ERR_BUSY);
    assert(st7789_frame_ready(&d, 0) == XIAOTAI_ERR_BUSY);
    return ++calls == fail_at ? XIAOTAI_FAIL : 0;
}
static int pin(xiaotai_gpio_t *p, uint32_t level, uint32_t ms)
{
    if (p == cfg.dc)
        dc = level;
    else if (p == cfg.reset) {
        ++reset_writes;
        last_reset_ms = ms;
        reset_level = (int)level;
        if (!level && reset_stall_ms) xiaotai_delay_ms(reset_stall_ms);
    } else {
        assert(p == cfg.light);
        last_light_ms = ms;
        if (!ms) {
            ++light_zero_timeouts;
            if (reject_zero_light_ms) return XIAOTAI_ERR_TIMEOUT;
        }
        if (!allow_light) assert(level == cfg.active_low);
    }
    return event((p == cfg.dc ? 0x200 : p == cfg.reset ? 0x300 : 0x400) + level);
}
static int send_bytes(xiaotai_spi_t *b, const xiaotai_spi_segment_t *s, uint32_t count, uint32_t ms)
{
    (void)ms;
    assert(b == bus && count == 1 && !s->pulse_cs && !s->rx && s->bytes && s->bytes <= 5);
    assert(dc ? !(s->bytes & 1) || s->bytes == 1 : s->bytes == 1);
    if (calls + 1 == stall_at) xiaotai_delay_ms(spi_stall_ms ? spi_stall_ms : 30);
    assert(n + s->bytes <= 64);
    int e = event(s->tx[0] + dc * 256);
    for (unsigned i = 1; i < s->bytes; i++)
        trace[n++] = s->tx[i] + 256;
    return e;
}
static int duty(xiaotai_pwm_t *p, uint32_t hz, uint32_t ppm, uint32_t *a, uint32_t *b)
{
    assert(p == cfg.pwm && hz == 5000);
    if (!allow_light) assert(ppm == (cfg.active_low ? 1000000u : 0u));
    *a = hz;
    *b = ppm;
    return event(10000 + ppm);
}
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_gpio_ops_t g = {.write = pin};
    static const xiaotai_spi_ops_t s = {.transfer = send_bytes};
    static const xiaotai_pwm_ops_t p = {.set = duty};
    static const xiaotai_chip_cap_t caps[] = {{sizeof(*caps), 17, 1, 0, 0, 0, 5, sizeof(s), &s},
                                              {sizeof(*caps), 18, 1, 0, 0, 0, 32, sizeof(g), &g},
                                              {sizeof(*caps), 19, 1, 0, 0, 0, 5000, sizeof(p), &p}};
    return id >= 17 && id <= 19 ? caps + (id - 17) : NULL;
}
static const uint8_t pixels[] = {0xf8, 0, 7, 0xe0, 0, 31};
#define EXPECT(...)                                                                                          \
    do {                                                                                                     \
        const unsigned expected[] = {__VA_ARGS__};                                                           \
        assert(n == sizeof(expected) / sizeof(*expected) && !memcmp(trace, expected, sizeof(expected)));     \
        n = 0;                                                                                               \
    } while (0)
static void windows(void)
{
    assert(st7789_driver.open(&d, query, bus, &cfg, 1000) == XIAOTAI_ERR_INVALID_STATE);
    assert(!st7789_power(&d, true, 0));
    assert(st7789_write(&d, 0, 0, 0, 1, pixels, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7789_write(&d, 0, 0, 1, 0, pixels, 0, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7789_write(&d, 319, 239, 2, 1, pixels, 4, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7789_write(&d, 0, 240, 1, 1, pixels, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7789_write(&d, UINT32_MAX, 0, 2, 1, pixels, 4, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7789_write(&d, 0, 1, 1, UINT32_MAX, pixels, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7789_write(&d, 0, 0, 1, 1, NULL, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7789_write(&d, 0, 0, 1, 1, pixels, SIZE_MAX, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(st7789_write(&d, 0, 0, 2, 1, pixels, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    assert(!n);
    unsigned start = calls;
    assert(!st7789_write(&d, 317, 239, 3, 1, pixels, 6, 0));
    assert(calls - start == 13);
    EXPECT(0x200, 0x2a, 0x201, 0x101, 0x13d, 0x101, 0x13f, 0x200, 0x2b, 0x201, 0x100, 0x1ef, 0x100, 0x1ef,
           0x200, 0x2c, 0x201, 0x1f8, 0x100, 0x107, 0x1e0, 0x100, 0x11f);
    assert(!st7789_power(&d, false, 500));
    assert(xiaotai_time_us() - stamp[4] >= 120000);
    EXPECT(0x401, 0x200, 0x28, 0x200, 0x10);
    assert(!st7789_power(&d, false, 0));
    assert(st7789_frame_ready(&d, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7789_write(&d, 0, 0, 1, 1, pixels, 2, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!st7789_power(&d, true, 500));
    assert(stamp[2] - stamp[1] >= 120000);
    EXPECT(0x200, 0x11, 0x200, 0x36, 0x201, 0x160, 0x200, 0x3a, 0x201, 0x155, 0x200, 0x21, 0x200, 0x29);
    stall_at = calls + 2; // D/C, then the CASET transfer
    last_light_ms = 0;
    light_zero_timeouts = 0;
    reject_zero_light_ms = true;
    assert(st7789_write(&d, 0, 0, 1, 1, pixels, 2, 20) == XIAOTAI_ERR_TIMEOUT);
    reject_zero_light_ms = false;
    stall_at = 0;
    assert(!light_zero_timeouts && last_light_ms > 0 && last_light_ms <= 10);
    EXPECT(0x200, 0x2a, 0x401);
    assert(!st7789_close(&d, 1000));
    assert(!st7789_close(&d, 0));
    EXPECT(0x401, 0x300, 0x301, 0x200, 0x01);
}
static void faults(void)
{
    cfg = (st7789_config_t){.dc = cfg.dc,
                            .pwm = (void *)&handles[3],
                            .hz = 5000,
                            .brightness_ppm = 300000,
                            .width = 200,
                            .height = 300,
                            .col = 40,
                            .row = 20,
                            .mirror_y = true,
                            .bgr = true};
    cfg.light = cfg.dc;
    assert(st7789_driver.open(&d, query, bus, &cfg, 500) == XIAOTAI_ERR_INVALID_ARG);
    cfg.light = NULL;
    cfg.col = UINT32_MAX;
    assert(st7789_driver.open(&d, query, bus, &cfg, 500) == XIAOTAI_ERR_INVALID_ARG);
    cfg.col = 40;
    cfg.hz = 5001;
    assert(st7789_driver.open(&d, query, bus, &cfg, 500) == XIAOTAI_ERR_NOT_SUPPORTED);
    cfg.hz = 5000;
    assert(!n);
    assert(!st7789_driver.open(&d, query, bus, &cfg, 500));
    EXPECT(10000, 0x200, 0x1, 0x200, 0x11, 0x200, 0x36, 0x201, 0x188, 0x200, 0x3a, 0x201, 0x155, 0x200, 0x20,
           0x200, 0x29);
    assert(!st7789_write(&d, 199, 299, 1, 1, pixels, 2, 100));
    EXPECT(0x200, 0x2a, 0x201, 0x100, 0x1ef, 0x100, 0x1ef, 0x200, 0x2b, 0x201, 0x101, 0x13f, 0x101, 0x13f,
           0x200, 0x2c, 0x201, 0x1f8, 0x100);
    fail_at = calls + 13; // final pixel chunk, after the first pair of pixels
    assert(st7789_write(&d, 0, 0, 3, 1, pixels, 6, 100) == XIAOTAI_FAIL);
    assert(trace[n - 1] == 10000);
    assert(st7789_power(&d, true, 500) == XIAOTAI_ERR_INVALID_STATE);
    assert(st7789_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_ERR_INVALID_STATE);
    fail_at = calls + 1;
    assert(st7789_close(&d, 500) == XIAOTAI_FAIL);
    assert(!st7789_close(&d, 500));
    n = 0;
    cfg.active_low = true;
    cfg.width = 3;
    cfg.height = 1;
    assert(!st7789_driver.open(&d, query, bus, &cfg, 500));
    assert(!st7789_write(&d, 0, 0, 3, 1, pixels, sizeof(pixels), 100));
    fail_at = calls + 1; // PWM enable may already be committed
    allow_light = true;
    assert(st7789_frame_ready(&d, 100) == XIAOTAI_FAIL);
    allow_light = false;
    assert(st7789_frame_ready(&d, 100) == XIAOTAI_ERR_INVALID_STATE);
    assert(trace[n - 2] == 710000 && trace[n - 1] == 1010000);
    assert(!st7789_close(&d, 500));
    n = 0;
    fail_at = calls + 2; // D/C
    assert(st7789_driver.open(&d, query, bus, &cfg, 500) == XIAOTAI_FAIL);
    EXPECT(1010000, 0x200, 1010000);
    assert(!st7789_close(&d, 500));
    n = 0;
    assert(st7789_driver.open(&d, query, bus, &cfg, 5) == XIAOTAI_ERR_TIMEOUT);
    assert(!n);
    assert(!st7789_close(&d, 500));
}
static void first_frame_faults(void)
{
    // Two SPI chunks. A late success after the deadline is also a failure.
    for (unsigned i = 0; i < 4; ++i) {
        n = 0;
        cfg.active_low = i & 1;
        assert(!st7789_driver.open(&d, query, bus, &cfg, 500));
        unsigned chunk = calls + 12 + (i & 1);
        if (i < 2)
            fail_at = chunk;
        else
            stall_at = chunk;
        int e = st7789_write(&d, 0, 0, 3, 1, pixels, sizeof(pixels), 20);
        assert(e == (i < 2 ? XIAOTAI_FAIL : XIAOTAI_ERR_TIMEOUT));
        assert(calls == chunk + 1 && trace[n - 1] == (cfg.active_low ? 1010000u : 10000u));
        assert(st7789_frame_ready(&d, 100) == XIAOTAI_ERR_INVALID_STATE);
        assert(!st7789_close(&d, 500));
    }
    n = 0;
    cfg.active_low = false;
    assert(!st7789_driver.open(&d, query, bus, &cfg, 500));
    assert(!st7789_write(&d, 0, 0, 3, 1, pixels, sizeof(pixels), 100));
    allow_light = true;
    assert(!st7789_frame_ready(&d, 100));
    assert(trace[n - 1] == 310000);
    assert(!st7789_close(&d, 500));
    allow_light = false;
}

static uint8_t regs[4];
static bool selected;
static int respond(uint32_t addr, const uint8_t *tx, uint32_t len, uint8_t *rx, uint32_t m, uint32_t ms)
{
    (void)ms;
    assert(addr == 0x19 && tx[0] < 4);
    if (m) {
        assert(m == 1 && len == 1);
        *rx = regs[*tx];
    } else {
        assert(len == 2);
        regs[*tx] = tx[1];
    }
    if (!allow_light) assert(!(regs[1] & 8));
    if (selected) assert(!((regs[1] | regs[3]) & 1));
    return 0;
}
static void *writer(void *arg)
{
    (void)arg;
    for (unsigned i = 0; i < 100; i++) {
        int e;
        do {
            e = st7789_write(&d, 0, 0, 3, 1, pixels, 6, 1000);
        } while (e == XIAOTAI_ERR_BUSY);
        assert(!e);
    }
    return NULL;
}
static void integrated(uint32_t cs)
{
    const xiaotai_gpio_ops_t *g = xiaotai_chip_query(XIAOTAI_CHIP_GPIO)->ops;
    const xiaotai_spi_ops_t *s = xiaotai_chip_query(XIAOTAI_CHIP_SPI)->ops;
    const xiaotai_i2c_ops_t *i = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    xiaotai_spi_t *endpoint, *other;
    xiaotai_i2c_t *control;
    pca9557_t ext = {0};
    pca9557_config_t config = {0x19, 15, 5, 0};
    bus_host_i2c(0, respond);
    assert(!i->open(0, 400000, &control));
    assert(!pca9557_driver.open(&ext, xiaotai_chip_query, control, &config, 100));
    assert(!pca9557_bind(&ext, 0x80000000));
    assert(!s->open(1, cs, 0, 1000000, &endpoint));
    if (cs == XIAOTAI_SPI_CS_EXTERNAL) {
        assert(s->open(1, 3, 0, 1000000, &other) == XIAOTAI_ERR_BUSY);
        assert(!pca9557_write(&ext, 1, 0, 100));
        selected = true;
    }
    st7789_config_t panel = {.width = 3, .height = 1};
    assert(!g->open(0x80000001, 1, 0, 100, &panel.dc));
    assert(!g->open(0x80000002, 1, 1, 100, &panel.reset));
    assert(!g->open(0x80000003, 1, 0, 100, &panel.light));
    assert(!st7789_driver.open(&d, xiaotai_chip_query, endpoint, &panel, 1000));
    assert((regs[1] & 14) == 4);
    assert(!st7789_write(&d, 0, 0, 3, 1, pixels, sizeof(pixels), 100));
    assert((regs[1] & 14) == 6);
    allow_light = true;
    assert(!st7789_frame_ready(&d, 100));
    assert((regs[1] & 14) == 14);
    unsigned before = bus_host_bytes(1);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, writer, NULL));
    writer(NULL);
    assert(!pthread_join(thread, NULL));
    assert(bus_host_bytes(1) - before == 200 * 17);
    assert((regs[1] & 14) == 14);
    assert(!st7789_close(&d, 1000));
    assert((regs[1] & 14) == 4);
    allow_light = false;
    if (selected) {
        selected = false;
        assert(!pca9557_write(&ext, 1, 1, 100));
    }
    assert(!s->close(endpoint));
    assert(!g->close(panel.light) && !g->close(panel.reset) && !g->close(panel.dc));
    assert(!pca9557_unbind(&ext, 100));
    assert(!pca9557_close(&ext));
    assert(!i->close(control));
}
static void reopen_white(void)
{
    st7789_config_t saved = cfg;
    cfg.width = 1;
    cfg.height = 3;
    const uint8_t white[] = {255, 255, 255, 255, 255, 255};
    assert(!st7789_driver.open(&d, query, bus, &cfg, 1000));
    assert(!st7789_write(&d, 0, 0, 3, 1, white, sizeof(white), 100));
    allow_light = true;
    assert(!st7789_frame_ready(&d, 100));
    assert(trace[n - 1] == 0x400);
    assert(!st7789_close(&d, 500));
    allow_light = false;
    n = 0;
    // GRAM may still contain white across reset with power applied.
    assert(!st7789_driver.open(&d, query, bus, &cfg, 1000));
    for (unsigned i = 0; i < n; ++i) assert(trace[i] != 0x400);
    assert(!st7789_power(&d, true, 100));
    assert(!st7789_power(&d, false, 500));
    assert(!st7789_power(&d, true, 500));
    n = 0;
    const uint8_t black[6] = {0};
    assert(!st7789_write(&d, 0, 0, 3, 1, black, sizeof(black), 100));
    EXPECT(0x200, 0x2a, 0x201, 0x100, 0x100, 0x100, 0x102, 0x200, 0x2b, 0x201, 0x100, 0x100, 0x100,
           0x100, 0x200, 0x2c, 0x201, 0x100, 0x100, 0x100, 0x100, 0x100, 0x100);
    allow_light = true;
    assert(!st7789_frame_ready(&d, 100));
    assert(!st7789_frame_ready(&d, 100));
    EXPECT(0x400);
    assert(!st7789_power(&d, false, 500));
    EXPECT(0x401, 0x200, 0x28, 0x200, 0x10);
    assert(!st7789_power(&d, true, 500));
    EXPECT(0x200, 0x11, 0x200, 0x36, 0x201, 0x160, 0x200, 0x3a, 0x201, 0x155, 0x200, 0x21, 0x200, 0x29,
           0x400);
    assert(!st7789_close(&d, 500));
    allow_light = false;
    assert(st7789_frame_ready(&d, 100) == XIAOTAI_ERR_INVALID_STATE);
    cfg = saved;
    n = 0;
}

static void rollback_and_budget_guards(void)
{
    st7789_config_t saved = cfg;
    cfg = (st7789_config_t){.dc = (void *)&handles[1],
                            .reset = (void *)&handles[2],
                            .light = (void *)&handles[3],
                            .active_low = true,
                            .width = 240,
                            .height = 320,
                            .swap_xy = true,
                            .mirror_x = true,
                            .invert = true};
    fail_at = stall_at = 0;
    spi_stall_ms = reset_stall_ms = 0;
    allow_light = false;

    /* 1. open_panel() entry budget pre-check (HW reset: 361 ms, SW reset: 240 ms). */
    n = 0;
    reset_writes = 0;
    int64_t t0 = xiaotai_time_us();
    assert(st7789_driver.open(&d, query, bus, &cfg, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_driver.open(&d, query, bus, &cfg, 125) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_driver.open(&d, query, bus, &cfg, 361) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 50000 && !n && !reset_writes && !d.bus);

    cfg.reset = NULL;
    t0 = xiaotai_time_us();
    assert(st7789_driver.open(&d, query, bus, &cfg, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_driver.open(&d, query, bus, &cfg, 240) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 50000 && !n && !d.bus);

    /* 1b. Mid-open stall timeout: finish() inhibits backlight with non-zero bounded timeout. */
    light_zero_timeouts = 0;
    last_light_ms = 0;
    reject_zero_light_ms = true;
    spi_stall_ms = 190;
    stall_at = calls + 3; // light(off), D/C, SWRESET
    assert(st7789_driver.open(&d, query, bus, &cfg, 300) == XIAOTAI_ERR_TIMEOUT);
    reject_zero_light_ms = false;
    spi_stall_ms = 0;
    stall_at = 0;
    assert(!light_zero_timeouts && last_light_ms > 0 && last_light_ms <= 10 && d.fault);
    EXPECT(0x401, 0x200, 0x01, 0x401);
    assert(!st7789_close(&d, 500));

    /* 2. stop() / wake() / close(ACTIVE) entry budget pre-check (120 ms). */
    cfg.reset = (void *)&handles[2];
    n = 0;
    assert(!st7789_driver.open(&d, query, bus, &cfg, 600));
    n = 0;
    t0 = xiaotai_time_us();
    assert(st7789_power(&d, false, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_power(&d, false, 120) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 50000 && !n && !d.fault && d.awake);
    assert(st7789_close(&d, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_close(&d, 120) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 50000 && !n && !d.fault && d.awake && d.bus == bus);
    assert(!st7789_power(&d, false, 500));
    n = 0;
    t0 = xiaotai_time_us();
    assert(st7789_power(&d, true, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_power(&d, true, 120) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 50000 && !n && !d.fault && !d.awake);
    assert(!st7789_power(&d, true, 500));

    /* 3. Poll-only write failure (ms == 0) must still use non-zero cleanup for light off. */
    n = 0;
    light_zero_timeouts = 0;
    last_light_ms = 0;
    reject_zero_light_ms = true;
    fail_at = calls + 2; // D/C, CASET fails
    assert(st7789_write(&d, 0, 0, 1, 1, pixels, 2, 0) == XIAOTAI_FAIL);
    reject_zero_light_ms = false;
    fail_at = 0;
    assert(!light_zero_timeouts && last_light_ms > 0 && last_light_ms <= 10 && d.fault);

    /* 4. close(FAULT) entry budget pre-check (HW reset: 361 ms incl. 125U). */
    n = 0;
    reset_writes = 0;
    t0 = xiaotai_time_us();
    assert(st7789_close(&d, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_close(&d, 125) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_close(&d, 361) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 50000 && !n && !reset_writes && reset_level != 0);
    assert(d.fault && d.bus == bus);

    /* 4b. reset() mid-abort inside close(FAULT) releases RESX high with bounded timeout. */
    n = 0;
    reset_writes = 0;
    last_reset_ms = last_light_ms = 0;
    light_zero_timeouts = 0;
    reject_zero_light_ms = true;
    reset_stall_ms = 400;
    assert(st7789_close(&d, 500) == XIAOTAI_ERR_TIMEOUT);
    reset_stall_ms = 0;
    reject_zero_light_ms = false;
    assert(reset_writes == 2 && reset_level == 1 && last_reset_ms > 0 && last_reset_ms <= 10);
    assert(!light_zero_timeouts && last_light_ms > 0 && last_light_ms <= 10 && d.fault);
    n = 0;
    assert(!st7789_close(&d, 600) && !d.bus);

    /* 4c. close(FAULT) entry budget pre-check without HW reset (SW reset: 240 ms). */
    cfg.reset = NULL;
    n = 0;
    assert(!st7789_driver.open(&d, query, bus, &cfg, 500));
    fail_at = calls + 1;
    assert(st7789_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_FAIL);
    fail_at = 0;
    n = 0;
    t0 = xiaotai_time_us();
    assert(st7789_close(&d, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_close(&d, 125) == XIAOTAI_ERR_TIMEOUT);
    assert(st7789_close(&d, 240) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - t0 < 50000 && !n && d.fault && d.bus == bus);
    assert(!st7789_close(&d, 500) && !d.bus);

    /* 5. reset() mid-abort during open_panel() releases RESX high with bounded timeout. */
    cfg.reset = (void *)&handles[2];
    n = 0;
    reset_writes = 0;
    last_reset_ms = last_light_ms = 0;
    light_zero_timeouts = 0;
    reject_zero_light_ms = true;
    reset_stall_ms = 420;
    assert(st7789_driver.open(&d, query, bus, &cfg, 400) == XIAOTAI_ERR_TIMEOUT);
    reset_stall_ms = 0;
    reject_zero_light_ms = false;
    assert(reset_writes == 2 && reset_level == 1 && last_reset_ms > 0 && last_reset_ms <= 10);
    assert(!light_zero_timeouts && last_light_ms > 0 && last_light_ms <= 10 && d.fault);
    n = 0;
    assert(!st7789_close(&d, 600) && !d.bus);

    /* 5b. reset() pin-high failure retries bounded non-zero release, preserving first error. */
    n = 0;
    reset_writes = 0;
    last_reset_ms = 0;
    fail_at = calls + 3; // light(off), RESX low, RESX high
    assert(st7789_driver.open(&d, query, bus, &cfg, 600) == XIAOTAI_FAIL);
    fail_at = 0;
    assert(reset_writes == 3 && reset_level == 1 && last_reset_ms > 0 && last_reset_ms <= 10);
    n = 0;
    assert(!st7789_close(&d, 600) && !d.bus);

    cfg = saved;
    n = 0;
}

int main(void)
{
    reopen_white();
    assert(!strcmp(st7789_driver.model, "ST7789"));
    assert(!st7789_driver.open(&d, query, bus, &cfg, 1000));
    unsigned init[] = {0x401, 0x300, 0x301, 0x200, 1,     0x200, 17, 0x200, 54, 0x201,
                       0x160, 0x200, 58,    0x201, 0x155, 0x200, 33, 0x200, 41};
    assert(n == sizeof(init) / sizeof(*init) && !memcmp(trace, init, sizeof(init)));
    assert(stamp[2] - stamp[1] >= 1000 && stamp[4] - stamp[2] >= 120000 && stamp[6] - stamp[4] >= 120000 &&
           stamp[7] - stamp[6] >= 120000);
    n = 0;
    windows();
    faults();
    first_frame_faults();
    rollback_and_budget_guards();
    n = 0;
    cfg.pwm = NULL;
    cfg.hz = cfg.brightness_ppm = 0;
    cfg.active_low = false;
    assert(!st7789_driver.open(&d, query, bus, &cfg, 1000));
    n = 0;
    assert(!st7789_close(&d, 500));
    EXPECT(0x200, 0x28, 0x200, 0x10);
    integrated(XIAOTAI_SPI_CS_EXTERNAL);
    integrated(3);
    return 0;
}
