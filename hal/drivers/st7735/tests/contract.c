// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include "../st7735.h"
#include "xiaotai/port/os.h"
#include <string.h>

#define CHECK(call, expected) do { int result = (call); assert(result == (expected)); } while (0)
#define BAD XIAOTAI_ERR_INVALID_ARG
#define STATE XIAOTAI_ERR_INVALID_STATE
#define UNSUPPORTED XIAOTAI_ERR_NOT_SUPPORTED
#define OPEN() st7735_driver.open(&d, query, &cfg, 1000)
#define CLOSE() st7735_close(&d, 1000)

static unsigned pins[2];
static xiaotai_spi_t *const bus = (void *)&pins[0];
static st7735_t d;
static st7735_config_t cfg = {
    .controller = 1, .cs = 2, .dc = (void *)&pins[1],
    .width = 80, .height = 160, .col = 26, .row = 1, .bgr = true
};
static bool opened, dc, releasing, fail_release;
static unsigned calls, fail_at, stall_at, missing, n;
static int64_t now, stamp[256];
static uint16_t wire[256]; // bit 8 marks data
static const uint8_t pixels[] = {0xf8, 0, 7, 0xe0, 0, 31};

int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { now += 1000LL * ms; }

static int event(void)
{
    CHECK(st7735_close(&d, 0), XIAOTAI_ERR_BUSY);
    ++calls;
    if (calls == stall_at) now += 1000000;
    return calls == fail_at ? XIAOTAI_FAIL : 0;
}
static int acquire(uint32_t controller, uint32_t cs, uint32_t mode, uint32_t hz, xiaotai_spi_t **out)
{
    assert(!opened && controller == 1 && cs == 2 && !mode);
    assert(hz == (cfg.spi_hz ? cfg.spi_hz : 10000000));
    int e = event();
    if (!e) {
        *out = bus;
        opened = true;
    }
    return e;
}
static int release(xiaotai_spi_t *b)
{
    assert(opened && b == bus);
    releasing = true;
    if (fail_release) return XIAOTAI_ERR_BUSY;
    opened = releasing = false;
    return 0;
}
static int pin(xiaotai_gpio_t *p, uint32_t level, uint32_t ms)
{
    assert(opened && !releasing && p == cfg.dc && level <= 1 && ms);
    dc = level;
    return event();
}
static int transfer(xiaotai_spi_t *b, const xiaotai_spi_segment_t *s, uint32_t count, uint32_t ms)
{
    assert(opened && !releasing && b == bus && count == 1 && ms);
    assert(s->tx && !s->rx && !s->pulse_cs && s->bytes && s->bytes <= 4);
    assert(dc || s->bytes == 1);
    for (unsigned i = 0; i < s->bytes; ++i) {
        assert(n < 256);
        stamp[n] = now;
        wire[n++] = (dc << 8) | s->tx[i];
    }
    return event();
}
static xiaotai_spi_ops_t spi = {.open = acquire, .close = release, .transfer = transfer};
static xiaotai_gpio_ops_t gpio = {.write = pin};
static xiaotai_chip_cap_t caps[] = {
    {.struct_size = sizeof(*caps), .id = XIAOTAI_CHIP_SPI, .major = 1,
     .ops = &spi, .ops_size = sizeof(spi), .limit = 5},
    {.struct_size = sizeof(*caps), .id = XIAOTAI_CHIP_GPIO, .major = 1,
     .ops = &gpio, .ops_size = sizeof(gpio)}
};
static const xiaotai_chip_cap_t *query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_SPI || id == XIAOTAI_CHIP_GPIO);
    return missing == id ? NULL : &caps[id == XIAOTAI_CHIP_GPIO];
}

static void preflight(void)
{
    for (unsigned i = 0; i < 2; ++i) {
        xiaotai_chip_cap_t saved = caps[i];
        missing = saved.id;
        CHECK(OPEN(), UNSUPPORTED);
        missing = 0;
        caps[i].struct_size--;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = saved;
        caps[i].id = 0;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = saved;
        caps[i].major++;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = saved;
        caps[i].ops_size--;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = saved;
        caps[i].ops = NULL;
        CHECK(OPEN(), UNSUPPORTED);
        caps[i] = saved;
    }
    caps[0].limit = 1;
    CHECK(OPEN(), UNSUPPORTED);
    caps[0].limit = 5;
    spi.open = NULL;
    CHECK(OPEN(), UNSUPPORTED);
    spi.open = acquire;
    spi.close = NULL;
    CHECK(OPEN(), UNSUPPORTED);
    spi.close = release;
    spi.transfer = NULL;
    CHECK(OPEN(), UNSUPPORTED);
    spi.transfer = transfer;
    gpio.write = NULL;
    CHECK(OPEN(), UNSUPPORTED);
    gpio.write = pin;

    CHECK(st7735_driver.open(NULL, query, &cfg, 500), BAD);
    CHECK(st7735_driver.open(&d, NULL, &cfg, 500), BAD);
    CHECK(st7735_driver.open(&d, query, NULL, 500), BAD);
    CHECK(st7735_write(NULL, 0, 0, 1, 1, pixels, 2, 1), BAD);
    CHECK(st7735_power(NULL, true, 1), BAD);
    CHECK(st7735_invert(NULL, true, 1), BAD);
    CHECK(st7735_close(NULL, 1), BAD);
    CHECK(st7735_power(&d, true, 1), STATE);
    CHECK(CLOSE(), 0);
    st7735_config_t saved = cfg;
#define REJECT(field, value) do { cfg.field = value; CHECK(OPEN(), BAD); cfg = saved; } while (0)
    REJECT(dc, NULL);
    REJECT(cs, XIAOTAI_SPI_CS_EXTERNAL);
    REJECT(spi_hz, 10000001);
    REJECT(width, 0);
    REJECT(width, 81);
    REJECT(height, 128);
    REJECT(height, UINT32_MAX);
    REJECT(rotation, 360);
    REJECT(rotation, 91);
    REJECT(rotation, 90); // col 26 exceeds landscape margin
    REJECT(col, UINT32_MAX);
    REJECT(col, 53);
    REJECT(row, 3);
#undef REJECT
    assert(!calls && !opened);
}

static unsigned sequence(void)
{
    const uint16_t init[] = {
        1, 0x11, 0xb1, 0x105, 0x13a, 0x13a,
        0xc0, 0x1a8, 0x108, 0x184, 0xc1, 0x1c0, 0xc2, 0x10a, 0x100, 0xc5, 0x105,
        0xe0, 0x102, 0x11c, 0x107, 0x112, 0x137, 0x132, 0x129, 0x12d,
              0x129, 0x125, 0x12b, 0x139, 0x100, 0x101, 0x103, 0x110,
        0xe1, 0x103, 0x11d, 0x107, 0x106, 0x12e, 0x12c, 0x129, 0x12d,
              0x12e, 0x12e, 0x137, 0x13f, 0x100, 0x100, 0x102, 0x110,
        0x36, 0x108, 0x3a, 0x105, 0x20, 0x29
    };
    CHECK(OPEN(), 0);
    unsigned total = calls;
    assert(n == sizeof(init) / sizeof(*init) && !memcmp(wire, init, sizeof(init)));
    assert(stamp[1] - stamp[0] >= 120000 && stamp[2] - stamp[1] >= 120000);
    assert(d.state == ST7735_ACTIVE);
    CHECK(OPEN(), STATE);
    n = 0;
    CHECK(st7735_write(&d, 0, 0, 1, 1, NULL, 2, 10), BAD);
    CHECK(st7735_write(&d, 0, 0, 0, 1, pixels, 0, 10), BAD);
    CHECK(st7735_write(&d, 0, 0, 1, 0, pixels, 0, 10), BAD);
    CHECK(st7735_write(&d, UINT32_MAX, 0, 1, 1, pixels, 2, 10), BAD);
    CHECK(st7735_write(&d, 0, 0, 1, UINT32_MAX, pixels, 2, 10), BAD);
    CHECK(st7735_write(&d, 78, 159, 3, 1, pixels, 6, 10), BAD);
    CHECK(st7735_write(&d, 77, 160, 3, 1, pixels, 6, 10), BAD);
    CHECK(st7735_write(&d, 77, 159, 3, 1, pixels, 5, 10), BAD);
    CHECK(st7735_write(&d, 77, 159, 3, 1, pixels, 6, 10), 0);
    const uint16_t frame[] = {0x2a, 0x100, 0x167, 0x100, 0x169, 0x2b, 0x100, 0x1a0, 0x100, 0x1a0,
                              0x2c, 0x1f8, 0x100, 0x107, 0x1e0, 0x100, 0x11f};
    assert(n == 17 && !memcmp(frame, wire, sizeof(frame)));
    CHECK(st7735_invert(&d, true, 10), 0);
    CHECK(st7735_invert(&d, false, 10), 0);
    assert(wire[17] == 0x21 && wire[18] == 0x20);
    CHECK(st7735_power(&d, false, 500), 0);
    CHECK(st7735_power(&d, false, 500), 0);
    assert(d.state == ST7735_SLEEP && n == 21 && wire[19] == 0x28 && wire[20] == 0x10);
    CHECK(st7735_write(&d, 0, 0, 1, 1, pixels, 2, 10), STATE);
    CHECK(st7735_invert(&d, true, 10), STATE);
    CHECK(st7735_power(&d, true, 500), 0);
    assert(wire[21] == 0x11 && wire[n - 1] == 0x29 && d.state == ST7735_ACTIVE);
    CHECK(CLOSE(), 0);
    CHECK(CLOSE(), 0);
    assert(!opened && d.state == ST7735_CLOSED);
    return total;
}

static void faults(unsigned total)
{
    for (unsigned i = 1; i <= total; ++i) {
        calls = n = 0;
        fail_at = i;
        CHECK(OPEN(), XIAOTAI_FAIL);
        assert(!opened && d.state == ST7735_CLOSED);
        CHECK(CLOSE(), 0);
    }
    n = calls = 0;
    fail_at = 9;
    fail_release = true;
    CHECK(OPEN(), XIAOTAI_FAIL);
    assert(d.state == ST7735_CLOSE_ONLY && opened && releasing);
    CHECK(OPEN(), STATE);
    CHECK(st7735_power(&d, true, 500), STATE);
    CHECK(st7735_invert(&d, true, 500), STATE);
    CHECK(st7735_write(&d, 0, 0, 1, 1, pixels, 2, 10), STATE);
    CHECK(CLOSE(), XIAOTAI_ERR_BUSY);
    fail_release = false;
    CHECK(CLOSE(), 0);
    CHECK(CLOSE(), 0);
    fail_at = 0;
    CHECK(st7735_driver.open(&d, query, &cfg, 100), XIAOTAI_ERR_TIMEOUT);
    CHECK(CLOSE(), 0);
    stall_at = calls + total; // DISPON committed after deadline
    CHECK(OPEN(), XIAOTAI_ERR_TIMEOUT);
    assert(opened && d.state == ST7735_CLOSE_ONLY);
    CHECK(CLOSE(), 0);
    n = 0;
    CHECK(OPEN(), 0);
    CHECK(st7735_power(&d, false, 500), 0);
    fail_at = calls + 2;
    CHECK(st7735_power(&d, true, 500), XIAOTAI_FAIL);
    assert(d.state == ST7735_CLOSE_ONLY);
    CHECK(CLOSE(), 0);
    n = 0;
    CHECK(OPEN(), 0);
    fail_at = calls + 4;
    CHECK(st7735_write(&d, 0, 0, 1, 1, pixels, 2, 10), XIAOTAI_FAIL);
    assert(d.state == ST7735_CLOSE_ONLY);
    fail_at = calls + 2;
    CHECK(CLOSE(), XIAOTAI_FAIL);
    CHECK(CLOSE(), 0);
    CHECK(CLOSE(), 0);
    CHECK(OPEN(), 0);
    fail_at = calls + 2;
    CHECK(CLOSE(), XIAOTAI_FAIL);
    assert(d.state == ST7735_CLOSE_ONLY);
    CHECK(CLOSE(), 0);
}

static void budget_guards(void)
{
    /* 1. open_panel() 240 ms & ms == 0 preflight boundary (0 hardware calls, 0 delay). */
    unsigned before_calls = calls, before_n = n;
    int64_t before_now = now;
    CHECK(st7735_driver.open(&d, query, &cfg, 0), XIAOTAI_ERR_TIMEOUT);
    CHECK(st7735_driver.open(&d, query, &cfg, 240), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && !opened && d.state == ST7735_CLOSED);
    n = 0;
    CHECK(st7735_driver.open(&d, query, &cfg, 241), 0);
    assert(opened && d.state == ST7735_ACTIVE);
    CHECK(CLOSE(), 0);
    assert(!opened && d.state == ST7735_CLOSED);

    /* 2. ms == 0 rejected in write/invert/power/close without forwarding 0U to pin/transfer. */
    n = 0;
    CHECK(OPEN(), 0);
    before_calls = calls;
    before_n = n;
    before_now = now;
    CHECK(st7735_write(&d, 0, 0, 1, 1, pixels, 2, 0), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && d.state == ST7735_CLOSE_ONLY);
    CHECK(CLOSE(), 0);

    n = 0;
    CHECK(OPEN(), 0);
    before_calls = calls;
    before_n = n;
    before_now = now;
    CHECK(st7735_invert(&d, true, 0), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && d.state == ST7735_CLOSE_ONLY);
    CHECK(CLOSE(), 0);

    n = 0;
    CHECK(OPEN(), 0);
    before_calls = calls;
    before_n = n;
    before_now = now;
    CHECK(st7735_power(&d, false, 0), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && d.state == ST7735_CLOSE_ONLY);
    CHECK(CLOSE(), 0);

    n = 0;
    CHECK(OPEN(), 0);
    CHECK(st7735_power(&d, false, 500), 0);
    before_calls = calls;
    before_n = n;
    before_now = now;
    CHECK(st7735_power(&d, true, 0), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && d.state == ST7735_CLOSE_ONLY);
    CHECK(CLOSE(), 0);

    n = 0;
    CHECK(OPEN(), 0);
    before_calls = calls;
    before_n = n;
    before_now = now;
    CHECK(st7735_close(&d, 0), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && d.state == ST7735_CLOSE_ONLY && opened);
    CHECK(CLOSE(), 0);

    /* Mid-transfer deadline exhaustion between pin(dc) and spi->transfer must not forward 0U. */
    n = 0;
    CHECK(OPEN(), 0);
    before_n = n;
    stall_at = calls + 1; // stalls during dc pin write inside st7735_invert
    CHECK(st7735_invert(&d, true, 10), XIAOTAI_ERR_TIMEOUT);
    stall_at = 0;
    assert(n == before_n && d.state == ST7735_CLOSE_ONLY);
    CHECK(CLOSE(), 0);

    /* 3. shutdown_panel() ST7735_CLOSE_ONLY && d->gpio 240 ms mandatory-wait preflight. */
    n = 0;
    CHECK(OPEN(), 0);
    fail_at = calls + 1;
    CHECK(st7735_write(&d, 0, 0, 1, 1, pixels, 2, 10), XIAOTAI_FAIL);
    fail_at = 0;
    assert(d.state == ST7735_CLOSE_ONLY && opened);
    before_calls = calls;
    before_n = n;
    before_now = now;
    CHECK(st7735_close(&d, 0), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && d.state == ST7735_CLOSE_ONLY && opened);
    CHECK(st7735_close(&d, 150), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && d.state == ST7735_CLOSE_ONLY && opened);
    CHECK(st7735_close(&d, 240), XIAOTAI_ERR_TIMEOUT);
    assert(calls == before_calls && n == before_n && now == before_now && d.state == ST7735_CLOSE_ONLY && opened);
    CHECK(st7735_close(&d, 241), 0);
    assert(!opened && d.state == ST7735_CLOSED);
}

int main(void)
{
    preflight();
    unsigned total = sequence();
    faults(total);
    budget_guards();
    cfg.bgr = false;
    cfg.invert = true;
    cfg.spi_hz = 5000000;
    cfg.width = 128;
    for (unsigned i = 0; i < 100; ++i) {
        const unsigned mad[] = {0, 0x60, 0xc0, 0xa0};
        cfg.rotation = 90 * (i % 4);
        cfg.height = (i & 4) ? 128 : 160;
        cfg.col = (i & 1) ? 2 : 4;
        cfg.row = (i & 1) ? 4 : 2;
        n = 0;
        CHECK(st7735s_driver.open(&d, query, &cfg, UINT32_MAX), 0);
        assert(wire[n - 5] == 256 + mad[i % 4] && wire[n - 2] == 0x21);
        unsigned w = (i & 1) ? cfg.height : 128, h = (i & 1) ? 128 : cfg.height;
        CHECK(st7735_write(&d, w - 1, h - 1, 1, 1, pixels, 2, 10), 0);
        CHECK(st7735_write(&d, w, h - 1, 1, 1, pixels, 2, 10), BAD);
        CHECK(st7735_power(&d, false, 500), 0);
        unsigned before = n;
        CHECK(CLOSE(), 0);
        CHECK(CLOSE(), 0);
        assert(!opened && n == before);
    }
    return 0;
}
