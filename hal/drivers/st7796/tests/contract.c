// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../st7796.h"
#include "xiaotai/port/os.h"

#define CHECK(call, expected) do { int result = (call); assert(result == (expected)); } while (0)
#define OPEN() st7796_driver.open(&d, query, &cfg, 1000)
#define BAD XIAOTAI_ERR_INVALID_ARG
#define STATE XIAOTAI_ERR_INVALID_STATE
#define UNSUPPORTED XIAOTAI_ERR_NOT_SUPPORTED

static unsigned handles[3];
static xiaotai_spi_t *const bus = (void *)&handles[0];
static st7796_t d;
static st7796_config_t cfg = {.controller = 2, .cs = 23, .dc = (void *)&handles[1],
                              .reset = (void *)&handles[2], .width = 320, .height = 480};
static bool dc, owned, removed, fail_release, fail_open;
static unsigned n, calls, fail_at, fail_again, releases;
static unsigned delay_calls, reset_writes;
static uint32_t delay_total_ms, gpio_cost_ms, last_reset_ms;
static int reset_level = -1;
static bool check_reset_hold = true;
static int64_t now, low, stamp[512];
static uint16_t wire[512]; // D/C in bit 8
static const uint8_t pixels[] = {0xf8, 0, 7, 0xe0, 0, 31};

int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms)
{
    ++delay_calls;
    delay_total_ms += ms;
    now += 1000LL * ms;
}

static int acquire(uint32_t controller, uint32_t cs, uint32_t mode, uint32_t hz, xiaotai_spi_t **out)
{
    assert(!owned && controller == 2 && cs == 23 && !mode && hz == 10000000);
    if (fail_open) return XIAOTAI_FAIL;
    *out = bus;
    owned = true;
    removed = false;
    return 0;
}
static int release(xiaotai_spi_t *b)
{
    assert(owned && b == bus);
    ++releases;
    removed = true;
    if (fail_release) return XIAOTAI_ERR_BUSY;
    owned = false;
    return 0;
}
static int event(void)
{
    assert(owned && !removed);
    CHECK(st7796_close(&d, 0), XIAOTAI_ERR_BUSY);
    ++calls;
    if (calls == fail_again) return XIAOTAI_ERR_TIMEOUT;
    return calls == fail_at ? XIAOTAI_FAIL : 0;
}
static int pin(xiaotai_gpio_t *p, uint32_t level, uint32_t ms)
{
    assert(ms <= 1000 && level <= 1);
    if (p == cfg.dc) dc = level;
    else {
        assert(p == cfg.reset);
        ++reset_writes;
        last_reset_ms = ms;
        reset_level = (int)level;
        if (gpio_cost_ms) now += 1000LL * gpio_cost_ms;
        if (!level) low = now;
        else if (check_reset_hold) assert(now - low >= 10000);
    }
    return event();
}
static int transfer(xiaotai_spi_t *b, const xiaotai_spi_segment_t *s, uint32_t count, uint32_t ms)
{
    assert(b == bus && count == 1 && ms <= 1000 && !s->rx && !s->pulse_cs);
    assert(s->bytes && s->bytes <= 5 && s->tx && (dc || s->bytes == 1));
    for (unsigned i = 0; i < s->bytes; ++i) {
        assert(n < 512);
        stamp[n] = now;
        wire[n++] = (dc << 8) | s->tx[i];
    }
    return event();
}
static xiaotai_spi_ops_t spi = {acquire, transfer, release};
static xiaotai_gpio_ops_t gpio = {.write = pin};
static xiaotai_chip_cap_t caps[] = {
    {.struct_size = sizeof(*caps), .id = XIAOTAI_CHIP_DISCOVERY, .major = 1},
    {.struct_size = sizeof(*caps), .id = XIAOTAI_CHIP_SPI, .major = 1,
     .ops = &spi, .ops_size = sizeof(spi), .limit = 5},
    {.struct_size = sizeof(*caps), .id = XIAOTAI_CHIP_GPIO, .major = 1,
     .ops = &gpio, .ops_size = sizeof(gpio)}
};
static uint32_t missing = UINT32_MAX;
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    if (id == missing) return NULL;
    return &caps[id == XIAOTAI_CHIP_DISCOVERY ? 0 : id == XIAOTAI_CHIP_SPI ? 1 : 2];
}
static void validation(void)
{
    CHECK(st7796_driver.open(NULL, query, &cfg, 0), BAD);
    CHECK(st7796_driver.open(&d, NULL, &cfg, 0), BAD);
    CHECK(st7796_driver.open(&d, query, NULL, 0), BAD);
    CHECK(st7796_close(NULL, 0), BAD);
    CHECK(st7796_power(NULL, true, 0), BAD);
    CHECK(st7796_invert(NULL, true, 0), BAD);
    CHECK(st7796_write(NULL, 0, 0, 1, 1, pixels, 2, 0), BAD);
    st7796_config_t saved = cfg;
#define REJECT(field, value) do { cfg.field = (value); CHECK(OPEN(), BAD); cfg = saved; } while (0)
    REJECT(dc, NULL);
    REJECT(reset, cfg.dc);
    REJECT(cs, XIAOTAI_SPI_CS_EXTERNAL);
    REJECT(spi_hz, 10000001);
    REJECT(width, 0);
    REJECT(width, 321);
    REJECT(height, 479);
    REJECT(rotation, 90);
    REJECT(rotation, 45);
    REJECT(rotation, 360);
    REJECT(rotation, UINT32_MAX);
#undef REJECT
    for (unsigned i = 0; i < 3; ++i) {
        xiaotai_chip_cap_t c = caps[i];
        missing = c.id;
        CHECK(OPEN(), UNSUPPORTED);
        missing = UINT32_MAX;
        caps[i].major = 2;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = c;
        caps[i].id = 99;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = c;
        --caps[i].struct_size;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = c;
        if (!i) continue;
        --caps[i].ops_size;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = c;
        caps[i].ops = NULL;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = c;
    }
    caps[1].limit = 1;
    CHECK(OPEN(), UNSUPPORTED);
    caps[1].limit = 5;
    spi.open = NULL;
    CHECK(OPEN(), UNSUPPORTED);
    spi.open = acquire;
    spi.transfer = NULL;
    CHECK(OPEN(), UNSUPPORTED);
    spi.transfer = transfer;
    spi.close = NULL;
    CHECK(OPEN(), UNSUPPORTED);
    spi.close = release;
    gpio.write = NULL;
    CHECK(OPEN(), UNSUPPORTED);
    gpio.write = pin;
    assert(!calls && !owned && !releases);
}

static unsigned sequence(void)
{
    static const uint16_t init[] = {
        1, 0x11, 0x36, 0x100, 0x3a, 0x155, 0xf0, 0x1c3, 0xf0, 0x196,
        0xb4, 0x101, 0xb7, 0x1c6, 0xe8, 0x140, 0x18a, 0x100, 0x100, 0x129, 0x119, 0x1a5, 0x133,
        0xc1, 0x106, 0xc2, 0x1a7, 0xc5, 0x118,
        0xe0, 0x1f0, 0x109, 0x10b, 0x106, 0x104, 0x115, 0x12f, 0x154, 0x142, 0x13c, 0x117, 0x114, 0x118, 0x11b,
        0xe1, 0x1f0, 0x109, 0x10b, 0x106, 0x104, 0x103, 0x12d, 0x143, 0x142, 0x13b, 0x116, 0x114, 0x117, 0x11b,
        0xf0, 0x13c, 0xf0, 0x169, 0x20, 0x29
    };
    CHECK(OPEN(), 0);
    unsigned steps = calls;
    assert(n * sizeof(*wire) == sizeof(init) && !memcmp(init, wire, sizeof(init)));
    assert(stamp[0] >= 130000 && stamp[1] - stamp[0] >= 120000 && stamp[2] - stamp[1] >= 120000);
    CHECK(OPEN(), STATE);
    n = 0;
    CHECK(st7796_write(&d, 0, 0, 1, 1, NULL, 2, 0), BAD);
    CHECK(st7796_write(&d, 0, 0, 1, 1, pixels, 1, 0), BAD);
    CHECK(st7796_write(&d, 0, 0, 0, 1, pixels, 0, 0), BAD);
    CHECK(st7796_write(&d, 0, 0, 1, 0, pixels, 0, 0), BAD);
    CHECK(st7796_write(&d, 319, 0, 2, 1, pixels, 4, 0), BAD);
    CHECK(st7796_write(&d, 0, 480, 1, 1, pixels, 2, 0), BAD);
    CHECK(st7796_write(&d, UINT32_MAX, 0, 1, 1, pixels, 2, 0), BAD);
    CHECK(st7796_write(&d, 0, 1, 1, UINT32_MAX, pixels, 2, 0), BAD);
    CHECK(st7796_write(&d, 317, 479, 3, 1, pixels, 6, 0), 0);
    static const uint16_t window[] = {0x2a, 0x101, 0x13d, 0x101, 0x13f, 0x2b, 0x101, 0x1df,
                                      0x101, 0x1df, 0x2c, 0x1f8, 0x100, 0x107, 0x1e0, 0x100, 0x11f};
    assert(n * sizeof(*wire) == sizeof(window) && !memcmp(window, wire, sizeof(window)));
    n = 0;
    CHECK(st7796_invert(&d, true, 0), 0);
    CHECK(st7796_power(&d, false, 500), 0);
    CHECK(st7796_power(&d, false, 0), 0);
    assert(n == 3 && wire[0] == 0x21 && wire[1] == 0x28 && wire[2] == 0x10);
    CHECK(st7796_write(&d, 0, 0, 1, 1, pixels, 2, 0), STATE);
    CHECK(st7796_invert(&d, false, 0), STATE);
    CHECK(st7796_power(&d, true, 500), 0);
    assert(wire[3] == 0x11 && wire[n-2] == 0x21 && wire[n-1] == 0x29);
    CHECK(st7796_invert(&d, false, 0), 0);
    assert(wire[n-1] == 0x20);
    CHECK(st7796_close(&d, 500), 0);
    CHECK(st7796_close(&d, 0), 0);
    assert(releases == 1 && !owned);
    return steps;
}
static void failures(unsigned steps)
{
    fail_open = true;
    CHECK(OPEN(), XIAOTAI_FAIL);
    fail_open = false;
    for (unsigned i = 1; i <= steps; ++i) {
        calls = n = 0;
        fail_at = i;
        CHECK(OPEN(), XIAOTAI_FAIL);
        assert(!owned && d.state == ST7796_CLOSED);
        CHECK(st7796_close(&d, 0), 0);
    }
    calls = n = 0;
    fail_at = 12;
    fail_again = 13;
    CHECK(OPEN(), XIAOTAI_FAIL);
    assert(owned && d.state == ST7796_FAULT);
    CHECK(OPEN(), STATE);
    CHECK(st7796_close(&d, 500), 0);
    fail_at = calls + 10;
    fail_release = true;
    CHECK(OPEN(), XIAOTAI_FAIL);
    assert(d.state == ST7796_CLOSE_ONLY && owned);
    unsigned before = calls;
    CHECK(st7796_power(&d, true, 0), STATE);
    CHECK(st7796_invert(&d, false, 0), STATE);
    CHECK(st7796_write(&d, 0, 0, 1, 1, pixels, 2, 0), STATE);
    CHECK(OPEN(), STATE);
    CHECK(st7796_close(&d, 0), XIAOTAI_ERR_BUSY);
    fail_release = false;
    CHECK(st7796_close(&d, 0), 0);
    CHECK(st7796_close(&d, 0), 0);
    assert(before == calls && !owned);
    CHECK(st7796_driver.open(&d, query, &cfg, 20), XIAOTAI_ERR_TIMEOUT);
    assert(!owned);
    CHECK(st7796_close(&d, 500), 0);
    n = 0;
    CHECK(OPEN(), 0);
    CHECK(st7796_power(&d, false, 20), XIAOTAI_ERR_TIMEOUT);
    assert(d.state == ST7796_FAULT && owned);
    CHECK(st7796_close(&d, 100), XIAOTAI_ERR_TIMEOUT);
    CHECK(st7796_close(&d, 500), 0);
    CHECK(OPEN(), 0);
    CHECK(st7796_power(&d, false, 500), 0);
    fail_at = calls + 2;
    CHECK(st7796_power(&d, true, 500), XIAOTAI_FAIL);
    CHECK(st7796_close(&d, 500), 0);
    n = 0;
    CHECK(OPEN(), 0);
    fail_at = calls + 6;
    CHECK(st7796_write(&d, 0, 0, 1, 1, pixels, 2, 0), XIAOTAI_FAIL);
    assert(d.state == ST7796_FAULT);
    CHECK(st7796_close(&d, 500), 0);
    CHECK(OPEN(), 0);
    fail_at = calls + 2;
    CHECK(st7796_close(&d, 500), XIAOTAI_FAIL);
    CHECK(st7796_close(&d, 500), 0);
}
static void rollback_and_budget_guards(void)
{
    st7796_config_t saved = cfg;
    fail_at = fail_again = 0;
    fail_release = fail_open = false;

    /* 1. shutdown(FAULT) entry budget pre-check: HW reset 370 ms (incl. 125U), SW reset 240 ms. */
    n = 0;
    CHECK(OPEN(), 0);
    fail_at = calls + 1;
    CHECK(st7796_invert(&d, true, 100), XIAOTAI_FAIL);
    fail_at = 0;
    assert(d.state == ST7796_FAULT && owned);
    delay_calls = delay_total_ms = reset_writes = 0;
    unsigned before = calls;
    n = 0;
    CHECK(st7796_close(&d, 0), XIAOTAI_ERR_TIMEOUT);
    CHECK(st7796_close(&d, 125), XIAOTAI_ERR_TIMEOUT);
    CHECK(st7796_close(&d, 370), XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !n && !reset_writes);
    assert(reset_level != 0 && d.state == ST7796_FAULT && owned);
    CHECK(st7796_close(&d, 371), 0);
    assert(delay_total_ms == 370 && reset_writes == 2 && reset_level == 1);
    assert(d.state == ST7796_CLOSED && !owned);

    cfg.reset = NULL;
    n = 0;
    CHECK(OPEN(), 0);
    fail_at = calls + 1;
    CHECK(st7796_invert(&d, false, 100), XIAOTAI_FAIL);
    fail_at = 0;
    assert(d.state == ST7796_FAULT && owned);
    delay_calls = delay_total_ms = 0;
    before = calls;
    n = 0;
    CHECK(st7796_close(&d, 0), XIAOTAI_ERR_TIMEOUT);
    CHECK(st7796_close(&d, 125), XIAOTAI_ERR_TIMEOUT);
    CHECK(st7796_close(&d, 240), XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !n);
    assert(d.state == ST7796_FAULT && owned);
    CHECK(st7796_close(&d, 241), 0);
    assert(delay_total_ms == 240 && d.state == ST7796_CLOSED && !owned);

    /* 2. stop() & wake() entry budget pre-check (140 ms): zero blocking, no 0U SPI commands. */
    cfg = saved;
    n = 0;
    CHECK(OPEN(), 0);
    delay_calls = delay_total_ms = 0;
    before = calls;
    n = 0;
    CHECK(st7796_close(&d, 0), XIAOTAI_ERR_TIMEOUT);
    CHECK(st7796_close(&d, 140), XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !n);
    assert(d.state == ST7796_ACTIVE && owned);
    CHECK(st7796_close(&d, 141), 0);
    assert(delay_total_ms == 140 && n == 2 && wire[0] == 0x28 && wire[1] == 0x10 && !owned);

    n = 0;
    CHECK(OPEN(), 0);
    delay_calls = delay_total_ms = 0;
    before = calls;
    n = 0;
    CHECK(st7796_power(&d, false, 0), XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !n && d.state == ST7796_FAULT);
    CHECK(st7796_close(&d, 500), 0);

    n = 0;
    CHECK(OPEN(), 0);
    CHECK(st7796_power(&d, false, 500), 0);
    delay_calls = delay_total_ms = 0;
    before = calls;
    n = 0;
    CHECK(st7796_power(&d, true, 0), XIAOTAI_ERR_TIMEOUT);
    assert(!delay_calls && !delay_total_ms && calls == before && !n && d.state == ST7796_FAULT);
    CHECK(st7796_close(&d, 500), 0);

    /* 3. reset() mid-abort during open_panel() releases borrowed RESX high with bounded timeout. */
    n = 0;
    delay_calls = delay_total_ms = reset_writes = 0;
    last_reset_ms = 0;
    gpio_cost_ms = 381;
    check_reset_hold = false;
    CHECK(st7796_driver.open(&d, query, &cfg, 391), XIAOTAI_ERR_TIMEOUT);
    gpio_cost_ms = 0;
    check_reset_hold = true;
    assert(!delay_calls && !delay_total_ms && reset_writes == 2 && reset_level == 1);
    assert(last_reset_ms > 0 && last_reset_ms <= 10 && d.state == ST7796_FAULT && owned);
    CHECK(st7796_close(&d, 500), 0);

    /* 3b. reset() mid-abort inside shutdown(FAULT) releases RESX high with bounded timeout. */
    n = 0;
    CHECK(OPEN(), 0);
    fail_at = calls + 1;
    CHECK(st7796_invert(&d, true, 100), XIAOTAI_FAIL);
    fail_at = 0;
    delay_calls = delay_total_ms = reset_writes = 0;
    last_reset_ms = 0;
    gpio_cost_ms = 241;
    check_reset_hold = false;
    CHECK(st7796_close(&d, 371), XIAOTAI_ERR_TIMEOUT);
    gpio_cost_ms = 0;
    check_reset_hold = true;
    assert(delay_total_ms == 120 && reset_writes == 2 && reset_level == 1);
    assert(last_reset_ms > 0 && last_reset_ms <= 10 && d.state == ST7796_FAULT && owned);
    CHECK(st7796_close(&d, 500), 0);

    /* 3c. reset() pin-high failure retries bounded non-zero release, preserving first error. */
    n = 0;
    CHECK(OPEN(), 0);
    fail_at = calls + 1;
    CHECK(st7796_invert(&d, false, 100), XIAOTAI_FAIL);
    fail_at = calls + 2; // RESX low succeeds, RESX high fails
    reset_writes = 0;
    last_reset_ms = 0;
    CHECK(st7796_close(&d, 500), XIAOTAI_FAIL);
    fail_at = 0;
    assert(reset_writes == 3 && reset_level == 1 && last_reset_ms > 0 && last_reset_ms <= 10);
    CHECK(st7796_close(&d, 500), 0);

    cfg = saved;
    n = 0;
}
int main(void)
{
    validation();
    unsigned steps = sequence();
    failures(steps);
    rollback_and_budget_guards();
    cfg.reset = NULL;
    cfg.bgr = cfg.invert = true;
    for (unsigned i = 0; i < 100; ++i) {
        static const uint16_t orientation[] = {0x108, 0x168, 0x1c8, 0x1a8};
        n = 0;
        cfg.rotation = i % 4 * 90;
        cfg.width = i % 2 ? 480 : 320;
        cfg.height = i % 2 ? 320 : 480;
        cfg.mirror_y = i == 1;
        CHECK(OPEN(), 0);
        assert(wire[3] == (i == 1 ? 0x1e8 : orientation[i % 4]) && wire[n-2] == 0x21);
        CHECK(st7796_write(&d, cfg.width - 1, cfg.height - 1, 1, 1, pixels, 2, 0), 0);
        CHECK(st7796_power(&d, false, 500), 0);
        unsigned before = n;
        CHECK(st7796_close(&d, 0), 0);
        CHECK(st7796_close(&d, 0), 0);
        assert(n == before && !owned);
    }
    return 0;
}
