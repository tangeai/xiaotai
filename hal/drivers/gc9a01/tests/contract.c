// SPDX-License-Identifier: MIT
#include "../gc9a01.h"
#include "xiaotai/port/os.h"
#include <pthread.h>
#include <string.h>
#undef NDEBUG
#include <assert.h>

#define CHECK(expr) do { bool ok_ = (expr); assert(ok_); } while (0)

static unsigned handles[5];
static xiaotai_spi_t *const bus = (void *)&handles[0];
static gc9a01_t d;
static gc9a01_config_t cfg;
static const gc9a01_config_t panel = {
    .controller = 2, .cs = 3, .dc = (void *)&handles[1], .reset = (void *)&handles[2],
    .light = (void *)&handles[3], .width = 240, .height = 240,
    .bgr = true, .invert = true, .mirror_x = true, .mirror_y = true};
static bool opened, selected, dc, lit, allow_light, race;
static bool device_removed, missing_handle;
static bool reset_level = true, strict_gpio_timeout;
static unsigned bad_pwm;
static unsigned transfers, releases, release_failures, reset_low_count;
static unsigned calls, fail_at, stall_at, n, limit = 5, cmd;
static int64_t now, selected_at, last_clock, reset_low, reset_high, stamp[256];
static uint16_t wire[240 * 240 * 2 + 1024]; // bit 8 is D/C
static const uint8_t pixels[] = {0xf8, 0, 7, 0xe0, 0, 31};

int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { now += 1000LL * ms; }

static void *contend(void *unused)
{
    CHECK(gc9a01_display(&d, true, 0) == XIAOTAI_ERR_BUSY);
    CHECK(gc9a01_close(&d, 0) == XIAOTAI_ERR_BUSY);
    CHECK(gc9a01_power(&d, false, 0) == XIAOTAI_ERR_BUSY);
    CHECK(gc9a01_frame_ready(&d, 0) == XIAOTAI_ERR_BUSY);
    CHECK(gc9a01_write(&d, 0, 0, 1, 1, pixels, 2, 0) == XIAOTAI_ERR_BUSY);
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
    if (!e && !missing_handle) {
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
        if (strict_gpio_timeout && !ms) return XIAOTAI_ERR_TIMEOUT;
        if (!level) {
            reset_low = now;
            reset_level = false;
            ++reset_low_count;
        } else {
            assert(now - reset_low >= 10000);
            reset_high = now;
            reset_level = true;
        }
    } else if (p == cfg.external_cs) {
        assert(opened);
        // An expander may require a blocking bus transaction to release CS.
        if (level && !ms) return XIAOTAI_ERR_TIMEOUT;
        if (!level) selected_at = now;
        else if (selected && last_clock >= selected_at) assert(now > last_clock);
        selected = !level;
    } else {
        assert(p == cfg.light);
        if (strict_gpio_timeout && !ms) return XIAOTAI_ERR_TIMEOUT;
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
    *a = bad_pwm == 1 ? 0 : hz;
    *b = bad_pwm == 2 ? 1000001 : bad_pwm == 3 ? ppm + 1 : ppm;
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
    if (race) {
        pthread_t thread;
        race = false;
        CHECK(!pthread_create(&thread, NULL, contend, NULL));
        CHECK(!pthread_join(thread, NULL));
    }
    return event();
}
static const xiaotai_chip_cap_t *normal(uint32_t id)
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
static unsigned broken;
static xiaotai_chip_cap_t replacement;
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    if (id == broken) return replacement.struct_size ? &replacement : NULL;
    return normal(id);
}
static int start(void)
{
    allow_light = false;
    n = 0;
    return gc9a01_driver.open(&d, query, &cfg, 1000);
}
static void lifecycle(void)
{
    cfg = panel;
    CHECK(!start());
    static const uint16_t init[] = {
        0xfe, 0xef, 0xeb, 0x114, 0x84, 0x160, 0x85, 0x1ff, 0x86, 0x1ff, 0x87,
        0x1ff, 0x8e, 0x1ff, 0x8f, 0x1ff, 0x88, 0x10a, 0x89, 0x123, 0x8a, 0x100,
        0x8b, 0x180, 0x8c, 0x101, 0x8d, 0x103, 0x90, 0x108, 0x108, 0x108, 0x108,
        0xff, 0x160, 0x101, 0x104, 0xc3, 0x113, 0xc4, 0x113, 0xc9, 0x130, 0xbe,
        0x111, 0xe1, 0x110, 0x10e, 0xdf, 0x121, 0x10c, 0x102, 0xf0, 0x145, 0x109,
        0x108, 0x108, 0x126, 0x12a, 0xf1, 0x143, 0x170, 0x172, 0x136, 0x137, 0x16f,
        0xf2, 0x145, 0x109, 0x108, 0x108, 0x126, 0x12a, 0xf3, 0x143, 0x170, 0x172,
        0x136, 0x137, 0x16f, 0xed, 0x11b, 0x10b, 0xae, 0x177, 0xcd, 0x163, 0x70,
        0x107, 0x107, 0x104, 0x10e, 0x10f, 0x109, 0x107, 0x108, 0x103, 0xe8, 0x134,
        0x60, 0x138, 0x10b, 0x16d, 0x16d, 0x139, 0x1f0, 0x16d, 0x16d, 0x61, 0x138,
        0x1f4, 0x16d, 0x16d, 0x138, 0x1f7, 0x16d, 0x16d, 0x62, 0x138, 0x10d, 0x171,
        0x1ed, 0x170, 0x170, 0x138, 0x10f, 0x171, 0x1ef, 0x170, 0x170, 0x63, 0x138,
        0x111, 0x171, 0x1f1, 0x170, 0x170, 0x138, 0x113, 0x171, 0x1f3, 0x170, 0x170,
        0x64, 0x128, 0x129, 0x1f1, 0x101, 0x1f1, 0x100, 0x107, 0x66, 0x13c, 0x100,
        0x1cd, 0x167, 0x145, 0x145, 0x110, 0x100, 0x100, 0x100, 0x67, 0x100, 0x13c,
        0x100, 0x100, 0x100, 0x101, 0x154, 0x110, 0x132, 0x198, 0x74, 0x110, 0x145,
        0x180, 0x100, 0x100, 0x14e, 0x100, 0x98, 0x13e, 0x107, 0x99, 0x13e, 0x107,
        0x11, 0x36, 0x1c8, 0x3a, 0x155, 0x21, 0x29};
    assert(n == sizeof(init) / sizeof(*init) && !memcmp(wire, init, sizeof(init)));
    assert(stamp[0xfe] - reset_high >= 120000);
    assert(stamp[0x36] - stamp[0x11] >= 120000 && now - stamp[0x29] >= 20000);
    race = true;
    n = 0;
    CHECK(!gc9a01_write(&d, 237, 239, 3, 1, pixels, 6, 100));
    static const uint16_t last[] = {0x2a, 0x100, 0x1ed, 0x100, 0x1ef, 0x2b, 0x100, 0x1ef,
                                    0x100, 0x1ef, 0x2c, 0x1f8, 0x100, 0x107, 0x1e0, 0x100, 0x11f};
    assert(n == sizeof(last) / sizeof(*last) && !memcmp(wire, last, sizeof(last)));
    CHECK(!race && !lit && !gc9a01_power(&d, true, 0));
    CHECK(!gc9a01_power(&d, false, 500));
    assert(stamp[0x10] - stamp[0x28] >= 20000 && now - stamp[0x10] >= 120000);
    CHECK(gc9a01_frame_ready(&d, 0) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(gc9a01_write(&d, 0, 0, 1, 1, pixels, 2, 0) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(!gc9a01_power(&d, true, 500) && !lit);
    static const uint8_t black[240 * 240 * 2];
    n = 0;
    CHECK(!gc9a01_write(&d, 0, 0, 240, 240, black, sizeof(black), 500) && !lit);
    assert(n == sizeof(black) + 11);
    allow_light = true;
    CHECK(!gc9a01_frame_ready(&d, 100) && lit);
    CHECK(!gc9a01_frame_ready(&d, 0));
    CHECK(!gc9a01_power(&d, false, 500) && !lit);
    CHECK(!gc9a01_power(&d, true, 500) && lit);
    CHECK(!gc9a01_close(&d, 500) && !lit && !opened);
    CHECK(!start() && !lit);
    CHECK(!gc9a01_close(&d, 500));
}

static void geometry(void)
{
    for (unsigned i = 0; i < 16; ++i) {
        cfg = panel;
        cfg.mirror_x = i & 1;
        cfg.mirror_y = i & 2;
        cfg.rotation = (i >> 2) * 90;
        bool swap = i & 4;
        static const unsigned rotations[] = {0, 0x60, 0xc0, 0xa0};
        cfg.bgr = cfg.invert = false;
        cfg.width = 220;
        cfg.height = 200;
        cfg.col = swap ? 40 : 20;
        cfg.row = swap ? 20 : 40;
        CHECK(!start());
        unsigned bits = (i & 1) * 64 + (i & 2) * 64;
        bits ^= rotations[i >> 2];
        assert(wire[n - 5] == 256 + bits && wire[n - 2] == 0x20);
        unsigned x = swap ? 199 : 219, y = swap ? 219 : 199;
        n = 0;
        CHECK(!gc9a01_write(&d, x, y, 1, 1, pixels, 2, 100));
        unsigned col = 239, row = 239;
        assert(n == 13 && wire[1] == 256 + (col >> 8) && wire[2] == 256 + (col & 255));
        assert(wire[6] == 256 + (row >> 8) && wire[7] == 256 + (row & 255));
        unsigned before = calls;
#define BAD(...) CHECK(gc9a01_write(&d, __VA_ARGS__, 100) == XIAOTAI_ERR_INVALID_ARG)
        BAD(x + 1, y, 1, 1, pixels, 2);
        BAD(x, y, 1, 2, pixels, 4);
        BAD(0, 0, 0, 1, pixels, 0);
        BAD(0, 0, 1, 0, pixels, 0);
        BAD(0, UINT32_MAX, 1, 1, pixels, 2);
        BAD(1, 0, UINT32_MAX, 1, pixels, 0);
        BAD(0, 0, 1, 1, NULL, 2);
        BAD(0, 0, 1, 1, pixels, SIZE_MAX);
        BAD(0, 0, 1, 1, pixels, 1);
#undef BAD
        CHECK(calls == before && !gc9a01_close(&d, 500));
    }
    unsigned before = calls;
#define INVALID(field, value) do { cfg = panel; cfg.field = value; \
    CHECK(start() == XIAOTAI_ERR_INVALID_ARG); } while (0)
    INVALID(spi_hz, 10000001);
    INVALID(spi_hz, 40000000);
    INVALID(cs, XIAOTAI_SPI_CS_EXTERNAL);
    INVALID(external_cs, panel.reset);
    INVALID(col, UINT32_MAX);
    INVALID(row, 1);
    INVALID(width, 241);
    INVALID(height, 241);
    INVALID(width, 0);
    INVALID(dc, NULL);
    INVALID(reset, NULL);
    INVALID(rotation, 45);
    INVALID(rotation, 360);
    INVALID(rotation, UINT32_MAX);
    INVALID(hz, 1);
    INVALID(brightness_ppm, 1);
    INVALID(light, panel.dc);
    INVALID(height, 0);
    INVALID(reset, panel.dc);
    INVALID(light, panel.reset);
    INVALID(pwm, (void *)&handles[4]);
#undef INVALID
    cfg = panel;
    limit = 1;
    CHECK(start() == XIAOTAI_ERR_NOT_SUPPORTED && before == calls);
    limit = 3;
}
static int cycle(void)
{
    int e = start();
    if (!e) {
        assert(!lit && !selected);
        allow_light = true; // simulate completed external frame
        e = gc9a01_frame_ready(&d, 100);
    }
    if (!e) e = gc9a01_write(&d, 0, 0, 3, 1, pixels, 6, 100);
    if (!e) e = gc9a01_display(&d, false, 100);
    if (!e) e = gc9a01_display(&d, true, 100);
    if (!e) e = gc9a01_power(&d, false, 500);
    if (!e) e = gc9a01_power(&d, true, 500);
    if (!e) e = gc9a01_close(&d, 500);
    return e;
}
static void partial_release(bool from_fault)
{
    CHECK(!start() && !lit);
    allow_light = true;
    CHECK(!gc9a01_frame_ready(&d, 100) && lit);
    if (from_fault) {
        fail_at = calls + 1;
        CHECK(gc9a01_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_FAIL);
        fail_at = 0;
        assert(!lit);
    }
    unsigned before = releases;
    release_failures = 2;
    CHECK(gc9a01_close(&d, 1000) == XIAOTAI_FAIL);
    assert(releases == before + 1 && device_removed && opened && !selected && !lit);
    if (!from_fault) assert(cmd == 0x10);
    unsigned sent = transfers, events = calls;
    CHECK(start() == XIAOTAI_ERR_INVALID_STATE);
    CHECK(gc9a01_power(&d, true, 1000) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(gc9a01_frame_ready(&d, 100) == XIAOTAI_ERR_INVALID_STATE);
    CHECK(gc9a01_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_ERR_INVALID_STATE);
    int retry = gc9a01_close(&d, 1000);
    assert(transfers == sent && releases == before + 2);
    assert(retry == XIAOTAI_FAIL && opened && !selected && !lit);
    CHECK(start() == XIAOTAI_ERR_INVALID_STATE);
    if (from_fault) stall_at = calls + 1; // late success must not double-free
    CHECK(gc9a01_close(&d, 1) == (from_fault ? XIAOTAI_ERR_TIMEOUT : 0));
    stall_at = 0;
    assert(!opened && !selected && !lit && transfers == sent && releases == before + 3);
    CHECK(!gc9a01_close(&d, 0) && calls == events + 2);
    CHECK(!start() && !lit);
    CHECK(!gc9a01_write(&d, 0, 0, 1, 1, pixels, 2, 100));
    CHECK(!gc9a01_close(&d, 500) && !opened && !selected && !lit);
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
    CHECK(!start() && !lit);
    CHECK(!gc9a01_display(&d, false, 100) && !lit);
    allow_light = true;
    CHECK(!gc9a01_frame_ready(&d, 100) && !lit);
    CHECK(!gc9a01_display(&d, true, 100) && lit);
    CHECK(!gc9a01_close(&d, 500) && !lit);

    partial_release(false);
    partial_release(true);
    calls = 0;
    CHECK(!cycle() && !lit && !opened && !selected);
    unsigned steps = calls;
    for (unsigned i = 1; i <= steps; i++) {
        for (unsigned late = 0; late < 2; late++) {
            calls = 0;
            fail_at = late ? 0 : i;
            stall_at = late ? i : 0;
            CHECK(cycle() == (late ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL));
            fail_at = stall_at = 0;
            assert(!selected && !lit && reset_level);
            CHECK(gc9a01_frame_ready(&d, 0) == XIAOTAI_ERR_INVALID_STATE);
            CHECK(gc9a01_power(&d, true, 1000) == XIAOTAI_ERR_INVALID_STATE);
            CHECK(!gc9a01_close(&d, 1000) && !opened && !selected && !lit && reset_level);
        }
    }
    CHECK(!start() && !lit);
    CHECK(gc9a01_power(&d, false, 10) == XIAOTAI_ERR_TIMEOUT && !selected);
    CHECK(gc9a01_close(&d, 1) == XIAOTAI_ERR_TIMEOUT && !selected);
    CHECK(!gc9a01_close(&d, 1000) && !opened && !lit);
}
static void capabilities(void)
{
    unsigned before = calls;
    cfg = panel;
    cfg.light = NULL;
    cfg.pwm = (void *)&handles[3];
    cfg.hz = 5000;
    cfg.brightness_ppm = 1;
    const unsigned ids[] = {XIAOTAI_CHIP_SPI, XIAOTAI_CHIP_GPIO, XIAOTAI_CHIP_PWM};
    for (unsigned i = 0; i < 3; i++) {
        broken = ids[i];
        const xiaotai_chip_cap_t valid = *normal(broken);
#define REJECT(field, value) do { replacement = valid; replacement.field = value; \
        CHECK(start() == XIAOTAI_ERR_NOT_SUPPORTED); } while (0)
        REJECT(struct_size, 0);
        REJECT(struct_size, sizeof(valid) - 1);
        REJECT(id, 0);
        REJECT(major, 2);
        REJECT(ops, NULL);
        REJECT(ops_size, valid.ops_size - 1);
        if (!i) {
            REJECT(limit, 1);
            xiaotai_spi_ops_t spi = *(const xiaotai_spi_ops_t *)valid.ops;
            spi.open = NULL;
            REJECT(ops, &spi);
            spi.open = acquire;
            spi.transfer = NULL;
            REJECT(ops, &spi);
            spi.transfer = transfer;
            spi.close = NULL;
            REJECT(ops, &spi);
        } else if (i == 1) {
            xiaotai_gpio_ops_t gpio = {0};
            REJECT(ops, &gpio);
        } else {
            REJECT(limit, 4999);
            xiaotai_pwm_ops_t pwm = {0};
            REJECT(ops, &pwm);
        }
#undef REJECT
    }
    broken = 0;
    cfg.hz = 0;
    CHECK(start() == XIAOTAI_ERR_INVALID_ARG);
    cfg.hz = 5000;
    cfg.brightness_ppm = 0;
    CHECK(start() == XIAOTAI_ERR_INVALID_ARG);
    cfg.brightness_ppm = 1000001;
    CHECK(start() == XIAOTAI_ERR_INVALID_ARG);
    assert(before == calls);
    cfg.brightness_ppm = 500000;
    for (unsigned i = 1; i <= 3; ++i) {
        bad_pwm = i;
        CHECK(start() == XIAOTAI_ERR_INVALID_RESPONSE);
        bad_pwm = 0;
        CHECK(!gc9a01_close(&d, 500) && !opened);
    }
    cfg = panel;
    cfg.light = NULL;
    missing_handle = true;
    CHECK(start() == XIAOTAI_ERR_INVALID_RESPONSE);
    missing_handle = false;
    CHECK(!gc9a01_close(&d, 500));
    CHECK(!start());
    CHECK(!gc9a01_display(&d, false, 100));
    CHECK(!gc9a01_frame_ready(&d, 100));
    CHECK(!gc9a01_display(&d, true, 100));
    CHECK(!gc9a01_close(&d, 500));
    cfg.cs = XIAOTAI_SPI_CS_EXTERNAL;
    cfg.light = panel.light;
    xiaotai_gpio_t *aliases[] = {cfg.dc, cfg.reset, cfg.light};
    for (unsigned i = 0; i < 3; ++i) {
        cfg.external_cs = aliases[i];
        CHECK(start() == XIAOTAI_ERR_INVALID_ARG);
    }
}

static void states(void)
{
    cfg = panel;
    CHECK(gc9a01_driver.open(NULL, query, &cfg, 500) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(gc9a01_driver.open(&d, NULL, &cfg, 500) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(gc9a01_driver.open(&d, query, NULL, 500) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(gc9a01_close(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(gc9a01_frame_ready(NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(gc9a01_power(NULL, false, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(gc9a01_display(NULL, false, 0) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(gc9a01_write(NULL, 0, 0, 1, 1, pixels, 2, 0) == XIAOTAI_ERR_INVALID_ARG);
    for (unsigned sleep = 0; sleep < 2; sleep++) {
        CHECK(!start());
        CHECK(start() == XIAOTAI_ERR_INVALID_STATE);
        allow_light = true;
        CHECK(!gc9a01_frame_ready(&d, 100) && lit);
        CHECK(!gc9a01_display(&d, false, 100) && !lit && cmd == 0x28);
        unsigned before = calls;
        CHECK(!gc9a01_display(&d, false, 0) && calls == before);
        CHECK(!gc9a01_display(&d, true, 100) && lit && cmd == 0x29);
        if (sleep) {
            CHECK(!gc9a01_power(&d, false, 500));
            before = calls;
            CHECK(!gc9a01_power(&d, false, 0) && calls == before);
            CHECK(gc9a01_display(&d, true, 100) == XIAOTAI_ERR_INVALID_STATE);
        }
        before = calls;
        CHECK(!gc9a01_close(&d, 500) && !opened && !lit);
        assert(!sleep || calls == before + 1);
        before = calls;
        CHECK(!gc9a01_close(&d, 0) && calls == before);
    }
}

static void reset_and_stop_guards(void)
{
    /* 1. Insufficient reset budget during open() must NOT pull RESX low. */
    cfg = panel;
    reset_level = true;
    reset_low_count = 0;
    CHECK(gc9a01_driver.open(&d, query, &cfg, 5) == XIAOTAI_ERR_TIMEOUT);
    CHECK(reset_level && reset_low_count == 0);
    CHECK(!gc9a01_close(&d, 1000) && !opened && reset_level);

    /* 2. close(FAULT) with finite timeouts <= 250 ms (both 125 ms and 200 ms)
     *    must NOT pull RESX low or waste 120 ms sleeping. */
    CHECK(!start() && !lit && reset_level);
    fail_at = calls + 1;
    CHECK(gc9a01_write(&d, 0, 0, 1, 1, pixels, 2, 100) == XIAOTAI_FAIL);
    fail_at = 0;
    reset_low_count = 0;
    int64_t t0 = now;
    CHECK(gc9a01_close(&d, 125) == XIAOTAI_ERR_TIMEOUT);
    CHECK(reset_level && reset_low_count == 0 && now == t0);
    CHECK(gc9a01_close(&d, 200) == XIAOTAI_ERR_TIMEOUT);
    CHECK(reset_level && reset_low_count == 0 && now == t0);
    CHECK(!gc9a01_close(&d, 1000) && !opened && reset_level);

    /* 3. Mid-reset abort (pin low fail, pin low stall, pin high fail) must
     *    release borrowed RESX back HIGH using a non-zero bounded budget while
     *    preserving the first error. */
    strict_gpio_timeout = true;
    calls = 0;
    fail_at = 3; /* light(false)=1, spi->open=2, pin(reset, false)=3 */
    reset_level = true;
    reset_low_count = 0;
    CHECK(gc9a01_driver.open(&d, query, &cfg, 1000) == XIAOTAI_FAIL);
    fail_at = 0;
    CHECK(reset_low_count == 1 && reset_level);
    CHECK(!gc9a01_close(&d, 1000) && !opened && reset_level);

    calls = 0;
    stall_at = 3; /* exhausts 1000 ms budget during RESX low -> delay(10) times out */
    reset_level = true;
    reset_low_count = 0;
    CHECK(gc9a01_driver.open(&d, query, &cfg, 1000) == XIAOTAI_ERR_TIMEOUT);
    stall_at = 0;
    CHECK(reset_low_count == 1 && reset_level);
    CHECK(!gc9a01_close(&d, 1000) && !opened && reset_level);

    calls = 0;
    fail_at = 4; /* pin(reset, true)=4 fails */
    reset_level = true;
    reset_low_count = 0;
    CHECK(gc9a01_driver.open(&d, query, &cfg, 1000) == XIAOTAI_FAIL);
    fail_at = 0;
    CHECK(reset_low_count == 1 && reset_level);
    CHECK(!gc9a01_close(&d, 1000) && !opened && reset_level);
    strict_gpio_timeout = false;

    /* 4. Native CS stop() under timeout_ms == 0 or <= 140 ms must NOT emit
     *    doomed DISPOFF (0x28) while still extinguishing backlight safely. */
    CHECK(!start() && !lit);
    allow_light = true;
    CHECK(!gc9a01_frame_ready(&d, 100) && lit);
    unsigned before_xfers = transfers;
    cmd = 0;
    strict_gpio_timeout = true;
    CHECK(gc9a01_power(&d, false, 0) == XIAOTAI_ERR_TIMEOUT);
    strict_gpio_timeout = false;
    CHECK(transfers == before_xfers && cmd == 0 && !lit);
    CHECK(!gc9a01_close(&d, 1000) && !opened && !lit);

    CHECK(!start() && !lit);
    allow_light = true;
    CHECK(!gc9a01_frame_ready(&d, 100) && lit);
    before_xfers = transfers;
    cmd = 0;
    CHECK(gc9a01_power(&d, false, 140) == XIAOTAI_ERR_TIMEOUT);
    CHECK(transfers == before_xfers && cmd == 0 && !lit);
    CHECK(!gc9a01_close(&d, 1000) && !opened && !lit);

    CHECK(!start() && !lit);
    allow_light = true;
    CHECK(!gc9a01_frame_ready(&d, 100) && lit);
    before_xfers = transfers;
    cmd = 0;
    strict_gpio_timeout = true;
    CHECK(gc9a01_close(&d, 0) == XIAOTAI_ERR_TIMEOUT);
    strict_gpio_timeout = false;
    CHECK(transfers == before_xfers && cmd == 0 && !lit && opened);
    CHECK(!gc9a01_close(&d, 1000) && !opened && !lit);
}

int main(void)
{
    states();
    capabilities();
    lifecycle();
    geometry();
    faults(false);
    faults(true);
    reset_and_stop_guards();
    CHECK(!strcmp(gc9a01_driver.model, "GC9A01"));
    return 0;
}
