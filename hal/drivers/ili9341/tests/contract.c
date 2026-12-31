// SPDX-License-Identifier: MIT
#undef NDEBUG
#include "../ili9341.h"
#include "xiaotai/port/os.h"
#include <pthread.h>
#include <string.h>
#include <assert.h>

#define CHECK(call, expected) do { int result_ = (call); assert(result_ == (expected)); } while (0)

static unsigned handles[5];
static xiaotai_spi_t *const bus = (void *)&handles[0];
static ili9341_t d;
static ili9341_config_t cfg;
static const ili9341_config_t panel = {
    .controller = 2, .cs = 3, .dc = (void *)&handles[1], .reset = (void *)&handles[2],
    .light = (void *)&handles[3], .width = 320, .height = 240,
    .bgr = true, .invert = true, .rotation = 90};
static bool opened, selected, dc, lit, allow_light, race;
static bool device_removed, reset_asserted, fail_reset_release_once;
static unsigned transfers, releases, release_failures;
static unsigned calls, fail_at, stall_at, n, limit = 5, cmd;
static uint32_t slow_open_ms, slow_transfer_ms;
static uint32_t last_reset_release_ms, last_deselect_ms;
static int64_t now, selected_at, last_clock, reset_low, reset_high, stamp[256];
static uint16_t wire[320 * 240 * 2 + 128]; // bit 8 is D/C
static const uint8_t pixels[] = {0xf8, 0, 7, 0xe0, 0, 31};

int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { now += 1000LL * ms; }

static void *contend(void *unused)
{
    CHECK(ili9341_close(&d, 0), XIAOTAI_ERR_BUSY);
    CHECK(ili9341_invert(&d, true, 0), XIAOTAI_ERR_BUSY);
    CHECK(ili9341_power(&d, false, 0), XIAOTAI_ERR_BUSY);
    CHECK(ili9341_frame_ready(&d, 0), XIAOTAI_ERR_BUSY);
    CHECK(ili9341_write(&d, 0, 0, 1, 1, pixels, 2, 0), XIAOTAI_ERR_BUSY);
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
    *out = bus; // output is not owned unless open succeeds
    if (slow_open_ms) {
        now += 1000LL * slow_open_ms;
        slow_open_ms = 0;
    }
    int e = event();
    if (!e) {
        opened = true;
        device_removed = false;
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
    assert(p && level <= 1 && ms != 0);
    if (p == cfg.dc) dc = level;
    else if (p == cfg.reset) {
        if (!level) {
            reset_low = now;
            reset_asserted = true;
        } else {
            assert(now - reset_low >= 10000);
            last_reset_release_ms = ms;
            if (fail_reset_release_once) {
                fail_reset_release_once = false;
                (void)event();
                return XIAOTAI_FAIL; // failed before pin rose; cleanup retry must release RESX
            }
            reset_high = now;
            reset_asserted = false;
        }
    } else if (p == cfg.external_cs) {
        assert(opened);
        if (!level) selected_at = now;
        else {
            last_deselect_ms = ms;
            if (selected && last_clock >= selected_at) assert(now > last_clock);
        }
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
    assert(ms != 0);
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
    if (slow_transfer_ms) {
        now += 1000LL * slow_transfer_ms;
        slow_transfer_ms = 0;
    }
    last_clock = now;
    if (race) {
        pthread_t thread;
        race = false;
        CHECK(pthread_create(&thread, NULL, contend, NULL), 0);
        CHECK(pthread_join(thread, NULL), 0);
    }
    return event();
}
static const xiaotai_chip_cap_t *valid_query(uint32_t id)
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
static unsigned broken_id, defect;
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static xiaotai_chip_cap_t broken;
    static xiaotai_spi_ops_t spi;
    static const xiaotai_gpio_ops_t gpio = {0};
    static const xiaotai_pwm_ops_t pwm = {0};
    const xiaotai_chip_cap_t *cap = valid_query(id);
    if (id != broken_id) return cap;
    broken = *cap;
    switch (defect) {
    case 0: return NULL;
    case 1: broken.struct_size--; break;
    case 2: broken.id++; break;
    case 3: broken.major++; break;
    case 4: broken.ops = NULL; break;
    case 5: broken.ops_size--; break;
    default:
        if (id == XIAOTAI_CHIP_SPI) {
            spi = *(const xiaotai_spi_ops_t *)cap->ops;
            if (defect == 6) spi.open = NULL;
            if (defect == 7) spi.transfer = NULL;
            if (defect == 8) spi.close = NULL;
            broken.ops = &spi;
        } else if (id == XIAOTAI_CHIP_GPIO) broken.ops = &gpio;
        else if (defect == 6) broken.ops = &pwm;
        else broken.limit--;
    }
    return &broken;
}
static int start(void)
{
    allow_light = false;
    n = 0;
    return ili9341_driver.open(&d, query, &cfg, 1000);
}
static void lifecycle(void)
{
    cfg = panel;
    CHECK(start(), 0);
    static const uint16_t init[] = {
        1, 0xc0, 0x123, 0xc1, 0x100, 0xc5, 0x13e, 0x128, 0xc7, 0x186, 0x26, 0x101,
        0xe0, 0x10f, 0x131, 0x12b, 0x10c, 0x10e, 0x108, 0x14e, 0x1f1, 0x137, 0x107,
        0x110, 0x103, 0x10e, 0x109, 0x100,
        0xe1, 0x100, 0x10e, 0x114, 0x103, 0x111, 0x107, 0x131, 0x1c1, 0x148, 0x108,
        0x10f, 0x10c, 0x131, 0x136, 0x10f,
        0x11, 0x36, 0x128, 0x3a, 0x155, 0x21, 0x29};
    assert(n == sizeof(init) / sizeof(*init) && !memcmp(wire, init, sizeof(init)));
    assert(stamp[1] - reset_high >= 120000 && stamp[0xc0] - stamp[1] >= 120000);
    assert(stamp[0x36] - stamp[0x11] >= 120000 && now - stamp[0x29] >= 20000);
    race = true;
    n = 0;
    CHECK(ili9341_write(&d, 317, 239, 3, 1, pixels, 6, 100), 0);
    static const uint16_t last[] = {0x2a, 0x101, 0x13d, 0x101, 0x13f, 0x2b, 0x100, 0x1ef,
                                    0x100, 0x1ef, 0x2c, 0x1f8, 0x100, 0x107, 0x1e0, 0x100, 0x11f};
    assert(n == sizeof(last) / sizeof(*last) && !memcmp(wire, last, sizeof(last)));
    assert(!race);
    assert(!lit);
    CHECK(ili9341_power(&d, true, 0), 0);
    CHECK(ili9341_power(&d, false, 500), 0);
    assert(stamp[0x10] - stamp[0x28] >= 20000 && now - stamp[0x10] >= 120000);
    CHECK(ili9341_frame_ready(&d, 0), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ili9341_write(&d, 0, 0, 1, 1, pixels, 2, 0), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ili9341_power(&d, true, 500), 0);
    assert(!lit);
    static const uint8_t black[320 * 240 * 2];
    n = 0;
    CHECK(ili9341_write(&d, 0, 0, 320, 240, black, sizeof(black), 500), 0);
    assert(!lit);
    assert(n == sizeof(black) + 11);
    allow_light = true;
    CHECK(ili9341_frame_ready(&d, 100), 0);
    assert(lit);
    CHECK(ili9341_frame_ready(&d, 0), 0);
    CHECK(ili9341_power(&d, false, 500), 0);
    assert(!lit);
    CHECK(ili9341_power(&d, true, 500), 0);
    assert(lit);
    CHECK(ili9341_close(&d, 500), 0);
    assert(!lit);
    assert(!opened);
    CHECK(start(), 0);
    assert(!lit);
    CHECK(ili9341_close(&d, 500), 0);
}

static void geometry(void)
{
    for (unsigned i = 0; i < 4; ++i) {
        cfg = panel;
        cfg.rotation = i * 90;
        cfg.bgr = cfg.invert = false;
        cfg.reset = NULL;
        cfg.width = i % 2 ? 320 : 240;
        cfg.height = i % 2 ? 240 : 320;
        CHECK(start(), 0);
        static const unsigned orientation[] = {0x40, 0x20, 0x80, 0xe0};
        assert(wire[n - 5] == 256 + orientation[i] && wire[n - 2] == 0x20);
        unsigned x = cfg.width - 1, y = cfg.height - 1;
        n = 0;
        CHECK(ili9341_write(&d, x, y, 1, 1, pixels, 2, 100), 0);
        unsigned col = x, row = y;
        assert(n == 13 && wire[1] == 256 + (col >> 8) && wire[2] == 256 + (col & 255));
        assert(wire[6] == 256 + (row >> 8) && wire[7] == 256 + (row & 255));
        unsigned before = calls;
#define BAD(...) CHECK(ili9341_write(&d, __VA_ARGS__, 100), XIAOTAI_ERR_INVALID_ARG)
        BAD(x + 1, y, 1, 1, pixels, 2);
        BAD(x, y, 1, 2, pixels, 4);
        BAD(0, 0, 0, 1, pixels, 0);
        BAD(0, UINT32_MAX, 1, 1, pixels, 2);
        BAD(1, 0, UINT32_MAX, 1, pixels, 0);
        BAD(0, 0, 1, 1, NULL, 2);
        BAD(0, 0, 1, 1, pixels, SIZE_MAX);
        BAD(0, 0, 1, 1, pixels, 1);
#undef BAD
        assert(calls == before);
        CHECK(ili9341_close(&d, 500), 0);
    }
    unsigned before = calls;
#define INVALID(field, value) do { cfg = panel; cfg.field = value; \
    CHECK(start(), XIAOTAI_ERR_INVALID_ARG); } while (0)
    INVALID(spi_hz, 10000001);
    INVALID(spi_hz, 40000000);
    INVALID(cs, XIAOTAI_SPI_CS_EXTERNAL);
    INVALID(external_cs, panel.reset);
    INVALID(rotation, UINT32_MAX);
    INVALID(rotation, 360);
    INVALID(rotation, 45);
    INVALID(rotation, 0);
    INVALID(width, 319);
    INVALID(dc, NULL);
    INVALID(width, 321);
    INVALID(height, 0);
    INVALID(reset, panel.dc);
    INVALID(light, panel.reset);
    INVALID(pwm, (void *)&handles[4]);
#undef INVALID
    cfg = panel;
    limit = 1;
    CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED);
    assert(before == calls);
    limit = 3;
}
static int cycle(void)
{
    int e = start();
    if (!e) {
        assert(!lit && !selected);
        allow_light = true; // simulate completed external frame
        e = ili9341_frame_ready(&d, 100);
    }
    if (!e) e = ili9341_write(&d, 0, 0, 3, 1, pixels, 6, 100);
    if (!e) e = ili9341_power(&d, false, 500);
    if (!e) e = ili9341_power(&d, true, 500);
    if (!e) e = ili9341_close(&d, 500);
    return e;
}
static void partial_release(bool from_fault)
{
    CHECK(start(), 0);
    assert(!lit);
    allow_light = true;
    CHECK(ili9341_frame_ready(&d, 100), 0);
    assert(lit);
    if (from_fault) {
        fail_at = calls + 1;
        CHECK(ili9341_write(&d, 0, 0, 1, 1, pixels, 2, 100), XIAOTAI_FAIL);
        fail_at = 0;
        assert(!lit);
    }
    unsigned before = releases;
    release_failures = 2;
    CHECK(ili9341_close(&d, 1000), XIAOTAI_FAIL);
    assert(releases == before + 1 && device_removed && opened && !selected && !lit);
    assert(cmd == (from_fault ? 0x01 : 0x10));
    unsigned sent = transfers, events = calls;
    CHECK(start(), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ili9341_power(&d, true, 1000), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ili9341_frame_ready(&d, 100), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ili9341_write(&d, 0, 0, 1, 1, pixels, 2, 100), XIAOTAI_ERR_INVALID_STATE);
    int retry = ili9341_close(&d, 1000);
    assert(transfers == sent && releases == before + 2);
    assert(retry == XIAOTAI_FAIL && opened && !selected && !lit);
    CHECK(start(), XIAOTAI_ERR_INVALID_STATE);
    if (from_fault) stall_at = calls + 1; // late success must not double-free
    CHECK(ili9341_close(&d, 1), (from_fault ? XIAOTAI_ERR_TIMEOUT : 0));
    stall_at = 0;
    assert(!opened && !selected && !lit && transfers == sent && releases == before + 3);
    CHECK(ili9341_close(&d, 0), 0);
    assert(calls == events + 2);
    CHECK(start(), 0);
    assert(!lit);
    CHECK(ili9341_write(&d, 0, 0, 1, 1, pixels, 2, 100), 0);
    CHECK(ili9341_close(&d, 500), 0);
    assert(!opened);
    assert(!selected);
    assert(!lit);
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
    CHECK(cycle(), 0);
    assert(!lit);
    assert(!opened);
    assert(!selected);
    unsigned steps = calls;
    for (unsigned i = 1; i <= steps; i++) {
        for (unsigned late = 0; late < 2; late++) {
            calls = 0;
            fail_at = late ? 0 : i;
            stall_at = late ? i : 0;
            CHECK(cycle(), (late ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_FAIL));
            fail_at = stall_at = 0;
            assert(!selected && !lit && !reset_asserted);
            CHECK(ili9341_frame_ready(&d, 0), XIAOTAI_ERR_INVALID_STATE);
            CHECK(ili9341_power(&d, true, 1000), XIAOTAI_ERR_INVALID_STATE);
            CHECK(ili9341_close(&d, 1000), 0);
            assert(!opened && !selected && !lit && !reset_asserted);
        }
    }
    CHECK(start(), 0);
    assert(!lit);
    CHECK(ili9341_power(&d, false, 10), XIAOTAI_ERR_TIMEOUT);
    assert(!selected);
    CHECK(ili9341_close(&d, 1), XIAOTAI_ERR_TIMEOUT);
    assert(!selected);
    CHECK(ili9341_close(&d, 1000), 0);
    assert(!opened);
    assert(!lit);
}
static void rejection(void)
{
    cfg = panel;
    CHECK(ili9341_driver.open(NULL, query, &cfg, 500), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ili9341_driver.open(&d, NULL, &cfg, 500), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ili9341_driver.open(&d, query, NULL, 500), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ili9341_close(NULL, 0), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ili9341_power(NULL, true, 0), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ili9341_invert(NULL, true, 0), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ili9341_frame_ready(NULL, 0), XIAOTAI_ERR_INVALID_ARG);
    CHECK(ili9341_write(NULL, 0, 0, 1, 1, pixels, 2, 0), XIAOTAI_ERR_INVALID_ARG);
    cfg.pwm = (void *)cfg.light;
    cfg.light = NULL;
    cfg.hz = 5000;
    cfg.brightness_ppm = 100000;
    const unsigned ids[] = {XIAOTAI_CHIP_SPI, XIAOTAI_CHIP_GPIO, XIAOTAI_CHIP_PWM};
    const unsigned cases[] = {9, 7, 8};
    for (unsigned i = 0; i < 3; ++i) {
        broken_id = ids[i];
        for (defect = 0; defect < cases[i]; ++defect) {
            CHECK(start(), XIAOTAI_ERR_NOT_SUPPORTED);
            assert(d.state == ILI9341_CLOSED && !calls);
        }
    }
    broken_id = 0;
}
static void recovery(void)
{
    cfg = panel;
    fail_at = calls + 10;
    stall_at = fail_at + 1; // cleanup failure must not replace the SPI error
    CHECK(start(), XIAOTAI_FAIL);
    assert(d.state == ILI9341_CLOSE_ONLY && !lit);
    fail_at = stall_at = 0;
    CHECK(ili9341_invert(&d, false, 100), XIAOTAI_ERR_INVALID_STATE);
    CHECK(ili9341_close(&d, 1000), 0);
    for (unsigned i = 0; i < 100; ++i) {
        CHECK(start(), 0);
        assert(d.state == ILI9341_ACTIVE);
        CHECK(ili9341_invert(&d, false, 100), 0);
        assert(cmd == 0x20);
        CHECK(ili9341_invert(&d, true, 100), 0);
        assert(cmd == 0x21);
        if (i % 2) {
            CHECK(ili9341_power(&d, false, 500), 0);
            assert(d.state == ILI9341_SLEEP);
            CHECK(ili9341_invert(&d, false, 100), XIAOTAI_ERR_INVALID_STATE);
        }
        unsigned sent = transfers;
        CHECK(ili9341_close(&d, 500), 0);
        assert(transfers == sent + (i % 2 ? 0 : 2));
        unsigned before = calls;
        CHECK(ili9341_close(&d, 0), 0);
        assert(calls == before && d.state == ILI9341_CLOSED);
    }
}
static void rollback_and_budget_guards(void)
{
    /* 1. open_panel() mandatory-wait preflight (with & without RESX) and ms == 0. */
    cfg = panel;
    unsigned before_calls = calls;
    int64_t before_now = now;
    CHECK(ili9341_driver.open(&d, query, &cfg, 0), XIAOTAI_ERR_TIMEOUT);
    CHECK(ili9341_driver.open(&d, query, &cfg, 250), XIAOTAI_ERR_TIMEOUT);
    CHECK(ili9341_driver.open(&d, query, &cfg, 390), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && now == before_now && !opened && !reset_asserted);
    assert(d.state == ILI9341_CLOSED);
    n = 0;
    CHECK(ili9341_driver.open(&d, query, &cfg, 391), 0);
    assert(opened && d.state == ILI9341_ACTIVE && !reset_asserted);
    CHECK(ili9341_close(&d, 500), 0);
    assert(!opened && d.state == ILI9341_CLOSED);

    cfg = panel;
    cfg.reset = NULL;
    before_calls = calls;
    before_now = now;
    CHECK(ili9341_driver.open(&d, query, &cfg, 0), XIAOTAI_ERR_TIMEOUT);
    CHECK(ili9341_driver.open(&d, query, &cfg, 260), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && now == before_now && !opened);
    assert(d.state == ILI9341_CLOSED);
    n = 0;
    CHECK(ili9341_driver.open(&d, query, &cfg, 261), 0);
    assert(opened && d.state == ILI9341_ACTIVE);
    CHECK(ili9341_close(&d, 500), 0);
    assert(!opened && d.state == ILI9341_CLOSED);

    /* 2. reset() mandatory-wait preflight after slow spi->open (250u with reset / 120u without). */
    cfg = panel;
    slow_open_ms = 200;
    int64_t before_reset_low = reset_low;
    before_now = now;
    unsigned before_transfers = transfers;
    CHECK(ili9341_driver.open(&d, query, &cfg, 450), XIAOTAI_ERR_TIMEOUT);
    assert(now == before_now + 200000 && reset_low == before_reset_low && !reset_asserted);
    assert(transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY && opened);
    CHECK(ili9341_close(&d, 1000), 0);
    assert(!opened && !reset_asserted && d.state == ILI9341_CLOSED);

    cfg = panel;
    cfg.reset = NULL;
    slow_open_ms = 180;
    before_now = now;
    before_transfers = transfers;
    CHECK(ili9341_driver.open(&d, query, &cfg, 300), XIAOTAI_ERR_TIMEOUT);
    assert(now == before_now + 180000 && transfers == before_transfers);
    assert(d.state == ILI9341_CLOSE_ONLY && opened);
    CHECK(ili9341_close(&d, 1000), 0);
    assert(!opened && d.state == ILI9341_CLOSED);

    /* 3. close(CLOSE_ONLY, 125U) & exact 370U/371U (with reset) and 240U/241U (without reset). */
    cfg = panel;
    CHECK(start(), 0);
    fail_at = calls + 1;
    CHECK(ili9341_write(&d, 0, 0, 1, 1, pixels, 2, 100), XIAOTAI_FAIL);
    fail_at = 0;
    assert(d.state == ILI9341_CLOSE_ONLY && opened && !reset_asserted);
    before_now = now;
    before_transfers = transfers;
    before_reset_low = reset_low;
    CHECK(ili9341_close(&d, 125U), XIAOTAI_ERR_TIMEOUT);
    assert(now == before_now && transfers == before_transfers && reset_low == before_reset_low);
    assert(!reset_asserted && d.state == ILI9341_CLOSE_ONLY && opened);
    CHECK(ili9341_close(&d, 370U), XIAOTAI_ERR_TIMEOUT);
    assert(now == before_now && transfers == before_transfers && reset_low == before_reset_low);
    assert(!reset_asserted && d.state == ILI9341_CLOSE_ONLY && opened);
    CHECK(ili9341_close(&d, 371U), 0);
    assert(!opened && !reset_asserted && d.state == ILI9341_CLOSED);

    cfg = panel;
    cfg.reset = NULL;
    CHECK(start(), 0);
    fail_at = calls + 1;
    CHECK(ili9341_write(&d, 0, 0, 1, 1, pixels, 2, 100), XIAOTAI_FAIL);
    fail_at = 0;
    assert(d.state == ILI9341_CLOSE_ONLY && opened);
    before_now = now;
    before_transfers = transfers;
    CHECK(ili9341_close(&d, 125U), XIAOTAI_ERR_TIMEOUT);
    assert(now == before_now && transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY);
    CHECK(ili9341_close(&d, 240U), XIAOTAI_ERR_TIMEOUT);
    assert(now == before_now && transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY);
    CHECK(ili9341_close(&d, 241U), 0);
    assert(!opened && d.state == ILI9341_CLOSED);

    /* 4. RESX abort/failure cleanup: must release RESX high (RESX != 0) with bounded 10U ms budget. */
    cfg = panel;
    last_reset_release_ms = 0;
    stall_at = calls + 3; // light(false) = +1, spi->open = +2, pin(reset, false) = +3
    CHECK(start(), XIAOTAI_ERR_TIMEOUT);
    stall_at = 0;
    assert(!reset_asserted && last_reset_release_ms == 10U && d.state == ILI9341_CLOSE_ONLY);
    CHECK(ili9341_close(&d, 1000), 0);
    assert(!opened && !reset_asserted);

    last_reset_release_ms = 0;
    fail_at = calls + 3; // pin(reset, false) fails after potentially pulling RESX low
    CHECK(start(), XIAOTAI_FAIL);
    fail_at = 0;
    assert(!reset_asserted && last_reset_release_ms == 10U && now - reset_low >= 10000);
    assert(d.state == ILI9341_CLOSE_ONLY);
    CHECK(ili9341_close(&d, 1000), 0);
    assert(!opened && !reset_asserted);

    last_reset_release_ms = 0;
    fail_reset_release_once = true; // pin(reset, true) fails before raising RESX; retry must raise it
    CHECK(start(), XIAOTAI_FAIL);
    assert(!fail_reset_release_once && !reset_asserted && last_reset_release_ms == 10U);
    assert(d.state == ILI9341_CLOSE_ONLY);
    CHECK(ili9341_close(&d, 1000), 0);
    assert(!opened && !reset_asserted);

    /* 5. ms == 0 rejected across timed operations (pin/transfer assert(ms != 0) enforces no 0U passthrough). */
    for (unsigned mode = 0; mode < 2; ++mode) {
        cfg = panel;
        if (mode == 1) {
            cfg.pwm = (void *)cfg.light;
            cfg.light = NULL;
            cfg.active_low = true;
            cfg.hz = 5000;
            cfg.brightness_ppm = 300000;
        }
        CHECK(start(), 0);
        before_transfers = transfers;
        CHECK(ili9341_frame_ready(&d, 0), XIAOTAI_ERR_TIMEOUT);
        assert(!lit && transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY);
        CHECK(ili9341_close(&d, 0), XIAOTAI_ERR_TIMEOUT);
        assert(!lit && transfers == before_transfers && !reset_asserted && d.state == ILI9341_CLOSE_ONLY);
        CHECK(ili9341_close(&d, 1000), 0);

        CHECK(start(), 0);
        before_transfers = transfers;
        CHECK(ili9341_invert(&d, !cfg.invert, 0), XIAOTAI_ERR_TIMEOUT);
        assert(transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY);
        CHECK(ili9341_close(&d, 1000), 0);

        CHECK(start(), 0);
        before_transfers = transfers;
        CHECK(ili9341_write(&d, 0, 0, 1, 1, pixels, 2, 0), XIAOTAI_ERR_TIMEOUT);
        assert(transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY);
        CHECK(ili9341_close(&d, 1000), 0);

        CHECK(start(), 0);
        before_transfers = transfers;
        CHECK(ili9341_power(&d, false, 0), XIAOTAI_ERR_TIMEOUT);
        assert(transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY);
        CHECK(ili9341_close(&d, 1000), 0);

        CHECK(start(), 0);
        CHECK(ili9341_power(&d, false, 500), 0);
        before_transfers = transfers;
        CHECK(ili9341_power(&d, true, 0), XIAOTAI_ERR_TIMEOUT);
        assert(transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY);
        CHECK(ili9341_close(&d, 1000), 0);

        CHECK(start(), 0);
        before_transfers = transfers;
        CHECK(ili9341_close(&d, 0), XIAOTAI_ERR_TIMEOUT);
        assert(transfers == before_transfers && d.state == ILI9341_CLOSE_ONLY);
        CHECK(ili9341_close(&d, 1000), 0);
    }

    /* 6. deselect() zero-budget guard after xiaotai_delay_ms(1): never passes 0U, falls back to 10 ms cleanup. */
    cfg = panel;
    cfg.cs = XIAOTAI_SPI_CS_EXTERNAL;
    cfg.external_cs = (void *)&handles[4];
    CHECK(start(), 0);
    last_deselect_ms = 0;
    slow_transfer_ms = 8; // budget=10ms -> external_cs delay(1) + slow_transfer(8) => left=1ms -> deselect delay(1) => left=0
    n = 0;
    CHECK(ili9341_invert(&d, !cfg.invert, 10), XIAOTAI_ERR_TIMEOUT);
    assert(!selected && last_deselect_ms > 0 && last_deselect_ms <= 10U && d.state == ILI9341_CLOSE_ONLY);
    CHECK(ili9341_close(&d, 1000), 0);
    assert(!opened && !selected && !reset_asserted);
}
int main(void)
{
    rejection();
    recovery();
    lifecycle();
    geometry();
    faults(false);
    faults(true);
    rollback_and_budget_guards();
    assert(!strcmp(ili9341_driver.model, "ILI9341"));
    return 0;
}
