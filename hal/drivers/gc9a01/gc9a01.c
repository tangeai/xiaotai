// SPDX-License-Identifier: MIT
#include "gc9a01.h"
#include "xiaotai/port/os.h"

typedef struct {
    gc9a01_t *d;
    uint32_t ms;
    int64_t start;
} transaction_t;

static uint32_t left(transaction_t t)
{
    if (!t.ms || t.ms == UINT32_MAX) return t.ms;
    uint64_t elapsed = (xiaotai_time_us() - t.start) / 1000;
    return elapsed >= t.ms ? 0 : t.ms - elapsed;
}
static bool expired(transaction_t t) { return t.ms && !left(t); }
static int delay(transaction_t t, uint32_t ms)
{
    int64_t start = xiaotai_time_us();
    for (;;) {
        int64_t us = 1000LL * ms - (xiaotai_time_us() - start);
        if (us <= 0) return expired(t) ? XIAOTAI_ERR_TIMEOUT : 0;
        uint32_t remaining = (us + 999) / 1000;
        if (left(t) <= remaining) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(remaining);
    }
}
static int pin(transaction_t t, xiaotai_gpio_t *p, bool high)
{
    uint32_t ms = left(t);
    if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
    return t.d->gpio->write(p, high, ms);
}
static int light(transaction_t t, bool on)
{
    const gc9a01_config_t *c = &t.d->cfg;
    if (expired(t)) return XIAOTAI_ERR_TIMEOUT;
    if (c->light) return pin(t, c->light, on != c->active_low);
    if (!c->pwm) return 0;
    uint32_t duty = on ? c->brightness_ppm : 0, hz = 0, actual = 0;
    if (c->active_low) duty = 1000000 - duty;
    int e = t.d->pwm->set(c->pwm, c->hz, duty, &hz, &actual);
    if (e) return e;
    if (!hz || actual > 1000000 || (!on && actual != duty)) return XIAOTAI_ERR_INVALID_RESPONSE;
    return 0;
}

// Four-wire serial pauses at byte boundaries. Native selection
// belongs to the port. External CS spans the operation with millisecond
// guards around the clocks (30 ns minimum), including on failed transfers.
static int deselect(transaction_t t)
{
    gc9a01_t *d = t.d;
    if (!d->selected) return 0;
    xiaotai_delay_ms(1);
    int e = d->gpio->write(d->cfg.external_cs, 1, left(t));
    if (!e) d->selected = false;
    return e;
}
static int transmit(transaction_t t, bool data, const uint8_t *p, uint32_t len)
{
    gc9a01_t *d = t.d;
    int e = pin(t, d->cfg.dc, data);
    if (!e && d->cfg.external_cs && !d->selected) {
        if (left(t) <= 2) return XIAOTAI_ERR_TIMEOUT;
        d->selected = true; // even a failed assertion may have reached the pin
        e = pin(t, d->cfg.external_cs, false);
        if (!e) e = delay(t, 1);
    }
    while (!e && len) {
        uint32_t ms = left(t);
        if (t.ms && !ms) return XIAOTAI_ERR_TIMEOUT;
        uint32_t size = len < t.d->chunk ? len : t.d->chunk;
        xiaotai_spi_segment_t segment = {.tx = p, .bytes = size};
        e = t.d->spi->transfer(t.d->bus, &segment, 1, ms);
        p += size;
        len -= size;
    }
    return e;
}
static int command(transaction_t t, uint8_t cmd, const uint8_t *p, uint32_t len)
{
    int e = transmit(t, false, &cmd, 1);
    return e || !len ? e : transmit(t, true, p, len);
}
// GalaxyCore GC9A01A, ch. 6: use RESX rather than assuming opcode 01h.
static int reset(transaction_t t)
{
    int e = pin(t, t.d->cfg.reset, false);
    if (!e) e = delay(t, 10);
    if (!e) e = pin(t, t.d->cfg.reset, true);
    return e ? e : delay(t, 120);
}
static int configure(transaction_t t)
{
    // GalaxyCore GC9A01A sections 6.4.8-9: consecutive FE/EF unlock.
    // Module-specific power, gamma and gate timing values: Espressif
    // esp-bsp, components/lcd/esp_lcd_gc9a01, default panel profile.
    static const struct {
        uint8_t cmd, count, data[12];
    } init[] = {
        {0xfe, 0, {0}},
        {0xef, 0, {0}},
        {0xeb, 1, {0x14}},
        {0x84, 1, {0x60}},
        {0x85, 1, {0xff}},
        {0x86, 1, {0xff}},
        {0x87, 1, {0xff}},
        {0x8e, 1, {0xff}},
        {0x8f, 1, {0xff}},
        {0x88, 1, {0x0a}},
        {0x89, 1, {0x23}},
        {0x8a, 1, {0x00}},
        {0x8b, 1, {0x80}},
        {0x8c, 1, {0x01}},
        {0x8d, 1, {0x03}},
        {0x90, 4, {0x08, 0x08, 0x08, 0x08}},
        {0xff, 3, {0x60, 0x01, 0x04}},
        {0xc3, 1, {0x13}},
        {0xc4, 1, {0x13}},
        {0xc9, 1, {0x30}},
        {0xbe, 1, {0x11}},
        {0xe1, 2, {0x10, 0x0e}},
        {0xdf, 3, {0x21, 0x0c, 0x02}},
        {0xf0, 6, {0x45, 0x09, 0x08, 0x08, 0x26, 0x2a}},
        {0xf1, 6, {0x43, 0x70, 0x72, 0x36, 0x37, 0x6f}},
        {0xf2, 6, {0x45, 0x09, 0x08, 0x08, 0x26, 0x2a}},
        {0xf3, 6, {0x43, 0x70, 0x72, 0x36, 0x37, 0x6f}},
        {0xed, 2, {0x1b, 0x0b}},
        {0xae, 1, {0x77}},
        {0xcd, 1, {0x63}},
        {0x70, 9, {0x07, 0x07, 0x04, 0x0e, 0x0f, 0x09, 0x07, 0x08, 0x03}},
        {0xe8, 1, {0x34}},
        {0x60, 8, {0x38, 0x0b, 0x6d, 0x6d, 0x39, 0xf0, 0x6d, 0x6d}},
        {0x61, 8, {0x38, 0xf4, 0x6d, 0x6d, 0x38, 0xf7, 0x6d, 0x6d}},
        {0x62, 12, {0x38, 0x0d, 0x71, 0xed, 0x70, 0x70, 0x38, 0x0f, 0x71, 0xef, 0x70, 0x70}},
        {0x63, 12, {0x38, 0x11, 0x71, 0xf1, 0x70, 0x70, 0x38, 0x13, 0x71, 0xf3, 0x70, 0x70}},
        {0x64, 7, {0x28, 0x29, 0xf1, 0x01, 0xf1, 0x00, 0x07}},
        {0x66, 10, {0x3c, 0x00, 0xcd, 0x67, 0x45, 0x45, 0x10, 0x00, 0x00, 0x00}},
        {0x67, 10, {0x00, 0x3c, 0x00, 0x00, 0x00, 0x01, 0x54, 0x10, 0x32, 0x98}},
        {0x74, 7, {0x10, 0x45, 0x80, 0x00, 0x00, 0x4e, 0x00}},
        {0x98, 2, {0x3e, 0x07}},
        {0x99, 2, {0x3e, 0x07}},
    };
    for (size_t i = 0; i < sizeof(init) / sizeof(*init); ++i) {
        int e = command(t, init[i].cmd, init[i].data, init[i].count);
        if (e) return e;
    }
    return 0;
}
static int wake(transaction_t t)
{
    const gc9a01_config_t *c = &t.d->cfg;
    static const uint8_t rotation[] = {0, 0x60, 0xc0, 0xa0};
    uint8_t madctl = rotation[c->rotation / 90] ^ (c->mirror_y << 7) ^
                     (c->mirror_x << 6) ^ (c->bgr << 3);
    uint8_t format = 0x55;
    int e = command(t, 0x11, NULL, 0);
    if (!e) e = delay(t, 120);
    if (!e) e = command(t, 0x36, &madctl, 1);
    if (!e) e = command(t, 0x3a, &format, 1);
    if (!e) e = command(t, c->invert ? 0x21 : 0x20, NULL, 0);
    if (!e) e = command(t, 0x29, NULL, 0);
    if (!e) e = delay(t, 20); // module settling margin after display switching
    return e;
}
static int stop(transaction_t t)
{
    int e = light(t, false);
    if (!e) e = command(t, 0x28, NULL, 0);
    if (!e) e = delay(t, 20);
    if (!e) e = command(t, 0x10, NULL, 0);
    return e ? e : delay(t, 120);
}

static int enter(gc9a01_t *d)
{
    if (!d) return XIAOTAI_ERR_INVALID_ARG;
    return atomic_exchange(&d->busy, true) ? XIAOTAI_ERR_BUSY : 0;
}
static int leave(gc9a01_t *d, int e)
{
    atomic_store(&d->busy, false);
    return e;
}
// Once panel shutdown and CS release succeed, retire the output ops.
// A retained bus without GPIO ops is release-only: a failed close may
// already have removed the device, so never send SPI traffic again.
static int release_bus(transaction_t t)
{
    gc9a01_t *d = t.d;
    int e = 0;
    if (d->bus) {
        e = d->spi->close(d->bus);
        if (!e) d->bus = NULL; // late success still destroys the handle
        if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    }
    d->fault = e != 0;
    return leave(d, e);
}
static int finish(transaction_t t, int e, bool awake, bool visible, bool close)
{
    gc9a01_t *d = t.d;
    int release = deselect(t);
    if (!e) e = release;
    if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    // Restore a retained frame only after the wake transaction and CS release.
    if (!e && awake && !d->visible && visible && d->frame_ready) {
        e = light(t, true);
        if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    }
    if (close || e) d->frame_ready = false;
    if (!e && close) {
        d->awake = d->visible = false;
        d->gpio = NULL;
        d->pwm = NULL;
        return release_bus(t);
    }
    if (e) {
        // A zero-time poll cannot drive some virtual outputs. Give each
        // safety action a bounded cleanup attempt, preserving the first error.
        if (release) deselect((transaction_t){d, 10, xiaotai_time_us()});
        light((transaction_t){d, 10, xiaotai_time_us()}, false);
        d->fault = true;
    } else {
        d->awake = awake;
        d->visible = awake && visible;
        d->fault = false;
    }
    return leave(d, e);
}
static bool supports(const xiaotai_chip_cap_t *c, uint32_t id, size_t size, uint32_t limit)
{
    return c && c->struct_size >= sizeof(*c) && c->id == id && c->major == 1 && c->ops &&
           c->ops_size >= size && c->limit >= limit;
}
static bool fits(uint32_t x, uint32_t w, uint32_t limit) { return w && x < limit && w <= limit - x; }
static int open_panel(gc9a01_t *d, xiaotai_chip_query_t query, const gc9a01_config_t *c,
                      uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (d->bus || d->fault) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (!query || !c || !c->dc || !c->reset || c->rotation > 270 || c->rotation % 90 ||
        c->spi_hz > 10000000 ||
        (c->cs == XIAOTAI_SPI_CS_EXTERNAL) != (c->external_cs != NULL) ||
        (c->external_cs && (c->external_cs == c->dc || c->external_cs == c->reset ||
                            c->external_cs == c->light)) ||
        c->dc == c->reset || c->dc == c->light ||
        (c->light && (c->light == c->reset || c->pwm)) ||
        (c->pwm ? (!c->hz || !c->brightness_ppm || c->brightness_ppm > 1000000)
                : (c->hz || c->brightness_ppm)) ||
        !fits(c->col, c->rotation % 180 ? c->height : c->width, 240) ||
        !fits(c->row, c->rotation % 180 ? c->width : c->height, 240))
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    const xiaotai_chip_cap_t *s = query(XIAOTAI_CHIP_SPI), *g = query(XIAOTAI_CHIP_GPIO),
                             *p = c->pwm ? query(XIAOTAI_CHIP_PWM) : NULL;
    if (!supports(s, XIAOTAI_CHIP_SPI, sizeof(*d->spi), 2) ||
        !supports(g, XIAOTAI_CHIP_GPIO, sizeof(*d->gpio), 0) ||
        (c->pwm && !supports(p, XIAOTAI_CHIP_PWM, sizeof(*d->pwm), c->hz)))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->spi = s->ops;
    d->gpio = g->ops;
    d->pwm = p ? p->ops : NULL;
    if (!d->spi->open || !d->spi->close || !d->spi->transfer || !d->gpio->write ||
        (p && !d->pwm->set))
        return leave(d, XIAOTAI_ERR_NOT_SUPPORTED);
    d->chunk = s->limit & ~1u;
    d->cfg = *c;
    d->swap_xy = c->rotation % 180 != 0;
    d->visible = false;
    d->frame_ready = false;
    e = light(t, false);
    if (!e && expired(t)) e = XIAOTAI_ERR_TIMEOUT;
    // Conservative 10 MHz ceiling, four-wire write only.
    if (!e) e = d->spi->open(c->controller, c->cs, 0, c->spi_hz ? c->spi_hz : 10000000, &d->bus);
    if (!e && !d->bus) e = XIAOTAI_ERR_INVALID_RESPONSE;
    if (!e) e = reset(t);
    if (!e) e = configure(t);
    if (!e) e = wake(t);
    return finish(t, e, true, true, false);
}
const gc9a01_driver_t gc9a01_driver = {"GC9A01", open_panel};

int gc9a01_frame_ready(gc9a01_t *d, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus || d->fault || !d->awake) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (d->frame_ready) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (d->visible) e = light(t, true);
    if (!e) d->frame_ready = true;
    return finish(t, e, true, d->visible, false);
}

int gc9a01_display(gc9a01_t *d, bool on, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus || d->fault || !d->awake) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (d->visible == on) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (!on) e = light(t, false);
    if (!e) e = command(t, on ? 0x29 : 0x28, NULL, 0);
    if (!e) e = delay(t, 20);
    return finish(t, e, true, on, false);
}

int gc9a01_power(gc9a01_t *d, bool awake, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus || d->fault) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    if (d->awake == awake) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    return finish(t, awake ? wake(t) : stop(t), awake, awake, false);
}
int gc9a01_close(gc9a01_t *d, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus && !d->fault) return leave(d, 0);
    transaction_t t = {d, ms, xiaotai_time_us()};
    if (!d->gpio) return release_bus(t);
    if (d->fault) {
        // Last sleep/reset command and RESX state unknown. Wait out any
        // outstanding transition, then restore sleep-in/display-off defaults.
        e = light(t, false);
        if (!e) e = deselect(t);
        if (!e && d->bus) e = delay(t, 120);
        if (!e && d->bus) e = reset(t);
    } else if (d->awake)
        e = stop(t);
    return finish(t, e, false, false, true);
}

static int range(transaction_t t, uint8_t cmd, uint32_t start, uint32_t count)
{
    uint32_t end = start + count - 1;
    uint8_t bytes[] = {start >> 8, start, end >> 8, end};
    return command(t, cmd, bytes, 4);
}
int gc9a01_write(gc9a01_t *d, uint32_t x, uint32_t y, uint32_t w, uint32_t h, const uint8_t *pixels,
                   size_t bytes, uint32_t ms)
{
    int e = enter(d);
    if (e) return e;
    if (!d->bus || d->fault || !d->awake) return leave(d, XIAOTAI_ERR_INVALID_STATE);
    const gc9a01_config_t *c = &d->cfg;
    if (!pixels || !fits(x, w, d->swap_xy ? c->height : c->width) ||
        !fits(y, h, d->swap_xy ? c->width : c->height) || bytes != 2u * w * h)
        return leave(d, XIAOTAI_ERR_INVALID_ARG);
    transaction_t t = {d, ms, xiaotai_time_us()};
    e = range(t, 0x2a, x + c->col, w);
    if (!e) e = range(t, 0x2b, y + c->row, h);
    if (!e) e = command(t, 0x2c, pixels, (uint32_t)bytes);
    return finish(t, e, true, d->visible, false);
}
