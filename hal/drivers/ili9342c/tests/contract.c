// SPDX-License-Identifier: MIT
#include "../ili9342c.h"
#include "xiaotai/port/os.h"
#include <pthread.h>
#include <string.h>
#undef NDEBUG
#include <assert.h>

static unsigned handles[5];
static xiaotai_spi_t *const bus = (void *)&handles[0];
static ili9342c_t d;
static ili9342c_config_t cfg;
static const ili9342c_config_t panel = {
    .controller = 2, .cs = 3, .dc = (void *)&handles[1], .reset = (void *)&handles[2],
    .light = (void *)&handles[3], .width = 320, .height = 240,
    .bgr = true, .invert = true, .mirror_x = true, .mirror_y = true};
static bool opened, selected, dc, lit, allow_light, race;
static bool device_removed;
static unsigned transfers, releases, release_failures;
static unsigned calls, fail_at, stall_at, n, limit = 5, cmd;
static unsigned delay_calls, reset_writes, cs_zero_timeouts;
static uint32_t delay_total_ms, gpio_cost_ms, transfer_cost_ms;
static uint32_t last_reset_ms, last_cs_release_ms;
static int reset_level = -1;
static bool check_reset_hold = true, delay_oversleep_once;
static int64_t now, selected_at, last_clock, reset_low, reset_high, stamp[256];
static uint16_t wire[320 * 240 * 2 + 128]; // bit 8 is D/C
static const uint8_t pixels[] = {0xf8, 0, 7, 0xe0, 0, 31};

int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms)
{
    ++delay_calls;
    delay_total_ms += ms;
    now += 1000LL * ms;
    if (delay_oversleep_once) {
        delay_oversleep_once = false;
        now += 1000LL;
    }
}

static void *contend(void *unused)
{
    assert(ili9342c_close(&d, 0) == XIAOTAI_ERR_BUSY);
    assert(ili9342c_power(&d, false, 0) == XIAOTAI_ERR_BUSY);
    assert(ili9342c_frame_ready(&d, 0) == XIAOTAI_ERR_BUSY);
    assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 0) == XIAOTAI_ERR_BUSY);
    return unused;
}
static int event(void)
{
    contend(NULL);
    if (++calls == stall_at) now += 1000000;
    return calls == fail_at ? XIAOTAI_FAIL : 0;
}
static int acquire(uint32_t controller, uint32_t cs, uint32_t mode, uint32_t hz, xiaotai_spi_t **out)
{
    assert(!opened && !lit && controller == cfg.controller && cs == cfg.cs && !mode);
    assert(hz == (cfg.spi_hz ? cfg.spi_hz : 10000000));
    int e = event();
    if (!e) {
        opened = true;
        device_removed = false;
        *out = bus;
    }
    return e;
}
static int release(xiaotai_spi_t *b)
{
    assert(b == bus && opened && !selected && !lit);
    ++releases;
    int e = event();
    if (release_failures) {
        // The device is gone, but freeing the controller failed. Its
        // reservation and handle survive solely for another close.
        device_removed = true;
        --release_failures;
        return XIAOTAI_FAIL;
    }
    if (!e) opened = false;
    return e;
}
static int pin(xiaotai_gpio_t *p, uint32_t level, uint32_t ms)
{
    assert(p && level <= 1);
    if (p == cfg.dc) dc = level;
    else if (p == cfg.reset) {
        ++reset_writes;
        last_reset_ms = ms;
        reset_level = (int)level;
        if (gpio_cost_ms) now += 1000LL * gpio_cost_ms;
        if (!level) reset_low = now;
        else {
            if (check_reset_hold) assert(now - reset_low >= 10000);
            reset_high = now;
        }
    } else if (p == cfg.external_cs) {
        assert(opened);
        if (level) {
            last_cs_release_ms = ms;
            // An expander may require a blocking bus transaction to release CS.
            if (!ms) {
                ++cs_zero_timeouts;
                return XIAOTAI_ERR_TIMEOUT;
            }
        }
        if (!level) selected_at = now;
        else if (selected && last_clock >= selected_at) assert(now > last_clock);
        selected = !level;
    } else {
        assert(p == cfg.light);
        lit = level != cfg.active_low;
        assert(!lit || allow_light);
    }
    return event(); // even a failed write may have taken effect
}
static int duty(xiaotai_pwm_t *p, uint32_t hz, uint32_t ppm, uint32_t *a, uint32_t *b)
{
    assert(p == cfg.pwm && hz == 5000);
    unsigned value = cfg.active_low ? 1000000 - ppm : ppm;
    assert(!value || (allow_light && value == cfg.brightness_ppm));
    lit = value != 0;
    *a = hz;
    *b = ppm;
    return event();
}
static int transfer(xiaotai_spi_t *b, const xiaotai_spi_segment_t *s, uint32_t count, uint32_t ms)
{
    (void)ms;
    assert(opened && b == bus && count == 1 && !s->rx && s->tx && !s->pulse_cs);
    ++transfers;
    if (device_removed) return XIAOTAI_ERR_INVALID_STATE;
    assert(s->bytes && s->bytes <= limit && n + s->bytes <= sizeof(wire) / sizeof(*wire));
    if (cfg.external_cs) assert(selected && now > selected_at);
    if (!dc) {
        assert(s->bytes == 1);
        cmd = *s->tx;
        stamp[cmd] = now;
    } else if (cmd == 0x2c) assert(!(s->bytes & 1));
    for (unsigned i = 0; i < s->bytes; i++) wire[n++] = s->tx[i] + 256 * dc;
    last_clock = now;
    if (transfer_cost_ms) now += 1000LL * transfer_cost_ms;
    if (race) {
        pthread_t thread;
        race = false;
        assert(!pthread_create(&thread, NULL, contend, NULL));
        assert(!pthread_join(thread, NULL));
    }
    return event();
}
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_gpio_ops_t g = {.write = pin};
    static const xiaotai_spi_ops_t s = {.open = acquire, .transfer = transfer, .close = release};
    static const xiaotai_pwm_ops_t p = {.set = duty};
    static xiaotai_chip_cap_t caps[] = {{sizeof(*caps), 17, 1, 0, 0, 0, 5, sizeof(s), &s},
                                        {sizeof(*caps), 18, 1, 0, 0, 0, 32, sizeof(g), &g},
                                        {sizeof(*caps), 19, 1, 0, 0, 0, 5000, sizeof(p), &p}};
    caps[0].limit = limit;
    return id >= 17 && id <= 19 ? &caps[id - 17] : NULL;
}
static int start(void)
{
    allow_light = false;
    n = 0;
    return ili9342c_driver.open(&d, query, &cfg, 1000);
}
static void lifecycle(void)
{
    cfg = panel;
    assert(!start());
    // CoreS3-Lite board_display.c panel table, plus format and orientation.
    static const uint16_t init[] = {
        1, 0xc8, 0x1ff, 0x193, 0x142, 0xc0, 0x112, 0x112, 0xc1, 0x103, 0xc5, 0x1f2,
        0xb0, 0x1e0, 0xf6, 0x101, 0x100, 0x100,
        0xe0, 0x100, 0x10c, 0x111, 0x104, 0x111, 0x108, 0x137, 0x189, 0x14c, 0x106,
        0x10c, 0x10a, 0x12e, 0x134, 0x10f,
        0xe1, 0x100, 0x10b, 0x111, 0x105, 0x113, 0x109, 0x133, 0x167, 0x148, 0x107,
        0x10e, 0x10b, 0x12e, 0x133, 0x10f,
        0xb6, 0x108, 0x182, 0x11d, 0x104, 0x38, 0x11, 0x36, 0x1c8, 0x3a, 0x155, 0x21, 0x29};
    assert(n == sizeof(init) / sizeof(*init) && !memcmp(wire, init, sizeof(init)));
    assert(stamp[1] - reset_high >= 120000 && stamp[0xc8] - stamp[1] >= 120000);
    assert(stamp[0x36] - stamp[0x11] >= 120000 && now - stamp[0x29] >= 20000);
    race = true;
    n = 0;
    assert(!ili9342c_write(&d, 317, 239, 3, 1, pixels, 6, 100));
    static const uint16_t last[] = {0x2a, 0x101, 0x13d, 0x101, 0x13f, 0x2b, 0x100, 0x1ef,
                                    0x100, 0x1ef, 0x2c, 0x1f8, 0x100, 0x107, 0x1e0, 0x100, 0x11f};
    assert(n == sizeof(last) / sizeof(*last) && !memcmp(wire, last, sizeof(last)));
    assert(!race && !lit && !ili9342c_power(&d, true, 0));
    assert(!ili9342c_power(&d, false, 500));
    assert(stamp[0x10] - stamp[0x28] >= 20000 && now - stamp[0x10] >= 120000);
    assert(ili9342c_frame_ready(&d, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!ili9342c_power(&d, true, 500) && !lit);
    static const uint8_t black[320 * 240 * 2];
    n = 0;
    assert(!ili9342c_write(&d, 0, 0, 320, 240, black, sizeof(black), 500) && !lit);
    assert(n == sizeof(black) + 11);
    allow_light = true;
    assert(!ili9342c_frame_ready(&d, 100) && lit);
    assert(!ili9342c_frame_ready(&d, 0));
    assert(!ili9342c_power(&d, false, 500) && !lit);
    assert(!ili9342c_power(&d, true, 500) && lit);
    assert(!ili9342c_close(&d, 500) && !lit && !opened);
    assert(!start() && !lit);
    assert(!ili9342c_close(&d, 500));
}

static void geometry(void)
{
    for (unsigned i = 0; i < 8; ++i) {
        cfg = panel;
        cfg.mirror_x = i & 1;
        cfg.mirror_y = i & 2;
        cfg.swap_xy = i & 4;
        cfg.bgr = cfg.invert = false;
        cfg.reset = NULL;
        cfg.width = 300;
        cfg.height = 200;
        cfg.col = cfg.swap_xy ? 40 : 20;
        cfg.row = cfg.swap_xy ? 20 : 40;
        assert(!start());
        unsigned bits = (i & 1) * 64 + (i & 2) * 64 + (i & 4) * 8;
        assert(wire[n - 5] == 256 + bits && wire[n - 2] == 0x20);
        unsigned x = cfg.swap_xy ? 199 : 299, y = cfg.swap_xy ? 299 : 199;
        n = 0;
        assert(!ili9342c_write(&d, x, y, 1, 1, pixels, 2, 100));
        unsigned col = cfg.swap_xy ? 239 : 319, row = cfg.swap_xy ? 319 : 239;
        assert(n == 13 && wire[1] == 256 + (col >> 8) && wire[2] == 256 + (col & 255));
        assert(wire[6] == 256 + (row >> 8) && wire[7] == 256 + (row & 255));
        unsigned before = calls;
#define BAD(...) assert(ili9342c_write(&d, __VA_ARGS__, 100) == XIAOTAI_ERR_INVALID_ARG)
        BAD(x + 1, y, 1, 1, pixels, 2);
        BAD(x, y, 1, 2, pixels, 4);
        BAD(0, 0, 0, 1, pixels, 0);
        BAD(0, UINT32_MAX, 1, 1, pixels, 2);
        BAD(1, 0, UINT32_MAX, 1, pixels, 0);
        BAD(0, 0, 1, 1, NULL, 2);
        BAD(0, 0, 1, 1, pixels, SIZE_MAX);
        BAD(0, 0, 1, 1, pixels, 1);
#undef BAD
        assert(calls == before && !ili9342c_close(&d, 500));
    }
    unsigned before = calls;
#define INVALID(field, value) do { cfg = panel; cfg.field = value; \
    assert(start() == XIAOTAI_ERR_INVALID_ARG); } while (0)
    INVALID(spi_hz, 10000001);
    INVALID(spi_hz, 40000000);
    INVALID(cs, XIAOTAI_SPI_CS_EXTERNAL);
    INVALID(external_cs, panel.reset);
    INVALID(col, UINT32_MAX);
    INVALID(row, 1);
    INVALID(width, 321);
    INVALID(height, 0);
    INVALID(reset, panel.dc);
    INVALID(light, panel.reset);
    INVALID(pwm, (void *)&handles[4]);
#undef INVALID
    cfg = panel;
    limit = 1;
    assert(start() == XIAOTAI_ERR_NOT_SUPPORTED && before == calls);
    limit = 3;
}
static int cycle(void)
{
    int e = start();
    if (!e) {
        assert(!lit && !selected);
        allow_light = true; // simulate completed external frame
        e = ili9342c_frame_ready(&d, 100);
    }
    if (!e) e = ili9342c_write(&d, 0, 0, 3, 1, pixels, 6, 100);
    if (!e) e = ili9342c_power(&d, false, 500);
    if (!e) e = ili9342c_power(&d, true, 500);
    if (!e) e = ili9342c_close(&d, 500);
    return e;
}
static void partial_release(bool from_fault)
{
    assert(!start() && !lit);
    allow_light = true;
    assert(!ili9342c_frame_ready(&d, 100) && lit);
    if (from_fault) {
        fail_at = calls + 1;
        assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_FAIL);
        fail_at = 0;
        assert(!lit);
    }
    unsigned before = releases;
    release_failures = 2;
    assert(ili9342c_close(&d, 1000) == XIAOTAI_FAIL);
    assert(releases == before + 1 && device_removed && opened && !selected && !lit);
    assert(cmd == (from_fault ? 0x01 : 0x10));
    unsigned sent = transfers, events = calls;
    assert(start() == XIAOTAI_ERR_INVALID_STATE);
    assert(ili9342c_power(&d, true, 1000) == XIAOTAI_ERR_INVALID_STATE);
    assert(ili9342c_frame_ready(&d, 100) == XIAOTAI_ERR_INVALID_STATE);
    assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_ERR_INVALID_STATE);
    int retry = ili9342c_close(&d, 1000);
    assert(transfers == sent && releases == before + 2);
    assert(retry == XIAOTAI_FAIL && opened && !selected && !lit);
    assert(start() == XIAOTAI_ERR_INVALID_STATE);
    if (from_fault) stall_at = calls + 1; // late success must not double-free
    assert(ili9342c_close(&d, 1) == (from_fault ? XIAOTAI_ERR_TIMEOUT : 0));
    stall_at = 0;
    assert(!opened && !selected && !lit && transfers == sent && releases == before + 3);
    assert(!ili9342c_close(&d, 0) && calls == events + 2);
    assert(!start() && !lit);
    assert(!ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 100));
    assert(!ili9342c_close(&d, 500) && !opened && !selected && !lit);
}
static void faults(bool external)
{
    cfg = panel;
    if (external) {
        cfg.cs = XIAOTAI_SPI_CS_EXTERNAL;
        cfg.external_cs = (void *)&handles[4];
        cfg.spi_hz = 8000000;
        cfg.pwm = (void *)cfg.light;
        cfg.light = NULL;
        cfg.active_low = true;
        cfg.hz = 5000;
        cfg.brightness_ppm = 300000;
    }
    partial_release(false);
    partial_release(true);
    calls = 0;
    assert(!cycle() && !lit && !opened && !selected);
    unsigned steps = calls;
    for (unsigned i = 1; i <= steps; i++) {
        for (unsigned late = 0; late < 2; late++) {
            calls = 0;
            fail_at = late ? 0 : i;
            stall_at = late ? i : 0;
            assert(cycle() == (late ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL));
            fail_at = stall_at = 0;
            assert(!selected && !lit);
            assert(ili9342c_frame_ready(&d, 0) == XIAOTAI_ERR_INVALID_STATE);
            assert(ili9342c_power(&d, true, 1000) == XIAOTAI_ERR_INVALID_STATE);
            assert(!ili9342c_close(&d, 1000) && !opened && !selected && !lit);
        }
    }
    assert(!start() && !lit);
    assert(ili9342c_power(&d, false, 10) == XIAOTAI_ERR_TIMEOUT && !selected);
    assert(ili9342c_close(&d, 1) == XIAOTAI_ERR_TIMEOUT && !selected);
    assert(!ili9342c_close(&d, 1000) && !opened && !lit);
    assert(!cs_zero_timeouts);
}
static void rollback_and_budget_guards(void)
{
    /* 1. open_panel() entry budget pre-check: zero blocking, zero hardware touch. */
    cfg = panel;
    delay_calls = delay_total_ms = reset_writes = 0;
    unsigned before = calls;
    assert(ili9342c_driver.open(&d, query, &cfg, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(ili9342c_driver.open(&d, query, &cfg, 390) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !reset_writes && !opened);
    assert(!ili9342c_driver.open(&d, query, &cfg, 391) && opened && delay_total_ms == 390);
    assert(!ili9342c_close(&d, 500) && !opened);

    cfg = panel;
    cfg.reset = NULL;
    delay_calls = delay_total_ms = 0;
    before = calls;
    assert(ili9342c_driver.open(&d, query, &cfg, 260) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !opened);
    assert(!ili9342c_driver.open(&d, query, &cfg, 261) && opened && delay_total_ms == 260);
    assert(!ili9342c_close(&d, 500) && !opened);

    /* 2. stop() / wake() / close(ACTIVE) entry budget pre-check (140 ms native CS). */
    cfg = panel;
    assert(!start() && opened);
    delay_calls = delay_total_ms = 0;
    before = calls;
    assert(ili9342c_power(&d, false, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(ili9342c_power(&d, false, 140) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !d.fault);
    assert(!ili9342c_power(&d, false, 141) && delay_total_ms == 140);
    delay_calls = delay_total_ms = 0;
    before = calls;
    assert(ili9342c_power(&d, true, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(ili9342c_power(&d, true, 140) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !d.fault);
    assert(!ili9342c_power(&d, true, 141) && delay_total_ms == 140);
    delay_calls = delay_total_ms = 0;
    before = calls;
    assert(ili9342c_close(&d, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(ili9342c_close(&d, 140) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && opened && !d.fault);
    assert(!ili9342c_close(&d, 141) && delay_total_ms == 140 && !opened);

    /* 3. close(FAULT) budget pre-check: HW reset 370 ms (incl. 125U), SW reset 240 ms. */
    cfg = panel;
    assert(!start() && opened);
    fail_at = calls + 1;
    assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_FAIL);
    fail_at = 0;
    assert(d.fault);
    delay_calls = delay_total_ms = reset_writes = 0;
    before = calls;
    assert(ili9342c_close(&d, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(ili9342c_close(&d, 125) == XIAOTAI_ERR_TIMEOUT);
    assert(ili9342c_close(&d, 370) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !reset_writes);
    assert(reset_level != 0 && opened && d.fault);
    assert(!ili9342c_close(&d, 371) && delay_total_ms == 370 && reset_writes == 2);
    assert(reset_level == 1 && !opened && !d.fault);

    cfg = panel;
    cfg.reset = NULL;
    assert(!start() && opened);
    fail_at = calls + 1;
    assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_FAIL);
    fail_at = 0;
    delay_calls = delay_total_ms = 0;
    before = calls;
    assert(ili9342c_close(&d, 125) == XIAOTAI_ERR_TIMEOUT);
    assert(ili9342c_close(&d, 240) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && opened && d.fault);
    assert(!ili9342c_close(&d, 241) && delay_total_ms == 240 && !opened);

    /* 4. reset() mid-abort releases borrowed RESX high with bounded non-zero timeout. */
    cfg = panel;
    delay_calls = delay_total_ms = reset_writes = 0;
    last_reset_ms = 0;
    gpio_cost_ms = 381;
    check_reset_hold = false;
    assert(ili9342c_driver.open(&d, query, &cfg, 391) == XIAOTAI_ERR_TIMEOUT);
    gpio_cost_ms = 0;
    check_reset_hold = true;
    assert(!delay_calls && !delay_total_ms && reset_writes == 2 && reset_level == 1);
    assert(last_reset_ms > 0 && last_reset_ms <= 10);
    assert(!ili9342c_close(&d, 1000) && !opened);

    /* 4b. reset() mid-abort inside close(FAULT) releases RESX high with bounded timeout. */
    assert(!start() && opened);
    fail_at = calls + 1;
    assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_FAIL);
    fail_at = 0;
    delay_calls = delay_total_ms = reset_writes = 0;
    last_reset_ms = 0;
    gpio_cost_ms = 241;
    check_reset_hold = false;
    assert(ili9342c_close(&d, 371) == XIAOTAI_ERR_TIMEOUT);
    gpio_cost_ms = 0;
    check_reset_hold = true;
    assert(delay_total_ms == 120 && reset_writes == 2 && reset_level == 1);
    assert(last_reset_ms > 0 && last_reset_ms <= 10);
    assert(!ili9342c_close(&d, 1000) && !opened);

    /* 4c. reset() pin-high failure retries bounded non-zero release, preserving first error. */
    reset_writes = 0;
    last_reset_ms = 0;
    fail_at = calls + 4; // light(off), spi->open, RESX low, RESX high
    assert(ili9342c_driver.open(&d, query, &cfg, 1000) == XIAOTAI_FAIL);
    fail_at = 0;
    assert(reset_writes == 3 && reset_level == 1 && last_reset_ms > 0 && last_reset_ms <= 10);
    assert(!ili9342c_close(&d, 1000) && !opened);

    /* 5. deselect() budget exhaustion & oversleep never pass timeout_ms == 0U to external_cs. */
    cfg = panel;
    cfg.cs = XIAOTAI_SPI_CS_EXTERNAL;
    cfg.external_cs = (void *)&handles[4];
    delay_calls = delay_total_ms = 0;
    before = calls;
    assert(ili9342c_driver.open(&d, query, &cfg, 392) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && calls == before && !opened);
    assert(!ili9342c_driver.open(&d, query, &cfg, 393) && opened && !selected);

    /* 8 SPI chunks * 1 ms + 1 ms select delay = 9 ms -> left(t) == 1 ms entering deselect. */
    cs_zero_timeouts = 0;
    last_cs_release_ms = 0;
    transfer_cost_ms = 1;
    assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 10) == XIAOTAI_ERR_TIMEOUT);
    transfer_cost_ms = 0;
    assert(!selected && !cs_zero_timeouts && last_cs_release_ms > 0 && last_cs_release_ms <= 10);
    assert(d.fault);
    delay_calls = delay_total_ms = reset_writes = 0;
    before = calls;
    assert(ili9342c_close(&d, 372) == XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && calls == before && !reset_writes && opened);
    assert(!ili9342c_close(&d, 373) && !opened && !selected);

    /* Oversleep during deselect(1 ms) exhausts left(t) to 0 -> must not call gpio->write(..., 0). */
    assert(!start() && opened);
    cs_zero_timeouts = 0;
    last_cs_release_ms = 0;
    transfer_cost_ms = 1;
    delay_oversleep_once = true;
    assert(ili9342c_write(&d, 0, 0, 1, 1, pixels, 2, 11) == XIAOTAI_ERR_TIMEOUT);
    transfer_cost_ms = 0;
    delay_oversleep_once = false;
    assert(!selected && !cs_zero_timeouts && last_cs_release_ms > 0 && last_cs_release_ms <= 10);
    assert(!ili9342c_close(&d, 1000) && !opened && !selected);
}
int main(void)
{
    lifecycle();
    geometry();
    faults(false);
    faults(true);
    rollback_and_budget_guards();
    assert(!strcmp(ili9342c_driver.model, "ILI9342C"));
    return 0;
}
