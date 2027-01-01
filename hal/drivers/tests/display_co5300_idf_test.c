// SPDX-License-Identifier: MIT
/* The CO5300 part against simulated SPI panel and I2C calls: both touch
 * protocols, the visible-glass offset, panels without brightness control,
 * and what an open() that fails half way gives back. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "i2c_bus_esp.h"
#include "xiaotai/drivers/display_co5300.h"
#include "xiaotai/hal.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "display_dma_idf.h"

#include "output_query.h"
const xiaotai_chip_query_t xiaotai_output_query = panel_query;

static int s_token;
static xiaotai_i2c_bus_t *const s_bus = (xiaotai_i2c_bus_t *)(void *)&s_token;

static struct {
    /* Panel */
    int gap_calls, gap_x, gap_y, draws, first, last, bottom, brightness, percent;
    bool on, clearing, fail_io_del, fail_dma;
    size_t dma_bytes;
    /* Resources held */
    int spi, io, panel, device;
    /* Touch */
    uint8_t address, sent[3], reg[2], report[7];
    size_t sent_size, reg_size, read_size;
    int probes, writes, reads, removes;
    xiaotai_err_t probe, add, write, read, remove;
} s;

static void *s_blocks[64];
static size_t s_block_count;

/* A part lives for the whole run: the test releases the blocks at its end. */
void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (kind == XIAOTAI_MEM_DMA) {
        if (s.fail_dma) return NULL;
        s.dma_bytes = count * size;
    }
    void *block = calloc(count, size);
    assert(block && s_block_count < sizeof s_blocks / sizeof s_blocks[0]);
    s_blocks[s_block_count++] = block;
    return block;
}

void xiaotai_mem_free(void *block)
{
    assert(!block || block != dma.pending);
    for (size_t i = 0; i < s_block_count; ++i) {
        if (s_blocks[i] == block) s_blocks[i] = s_blocks[--s_block_count];
        else continue;
        break;
    }
    free(block);
}

static int quad_open(const xiaotai_spi_panel_config_t *c, xiaotai_spi_panel_t **p, uint32_t *align)
{
    assert(c->profile == XIAOTAI_SPI_PANEL_CO5300 && !c->mode && c->cs == 5 && c->dc == UINT32_MAX);
    assert(c->data[0] == 1 && c->data[3] == 4 && !s.spi);
    ++s.spi;
    ++s.io;
    ++s.panel;
    s.draws = s.bottom = 0;
    s.clearing = true;
    if (c->gap_x) ++s.gap_calls;
    s.gap_x = c->gap_x;
    int err = fake_open(c, p, align);
    dma.device = &s_token;
    return err;
}

static int quad_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *seq, uint32_t n, uint32_t ms)
{
    assert(p && ms && seq && n == 2);
    assert(seq[0].command == 0x3a && seq[0].bytes == 1 && *seq[0].params == 0x55);
    assert(seq[1].command == 0x11 && !seq[1].bytes && !seq[1].params && seq[1].delay_ms == 120);
    return 0;
}

static int quad_close(xiaotai_spi_panel_t *p, uint32_t ms)
{
    assert(p && ms && !dma.pending && s.io == 1 && !s.on);
    s.panel = 0;
    if (s.fail_io_del) return XIAOTAI_FAIL;
    --s.io;
    --s.spi;
    return 0;
}

static int quad_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, uint32_t ms)
{
    assert(p && ms && !dma.pending);
    if (op == XIAOTAI_SPI_PANEL_DISPLAY) {
        if (s.clearing) assert(value && s.bottom == (s.gap_x ? 448 : 480));
        s.clearing = false;
        s.on = value;
    } else if (op == XIAOTAI_SPI_PANEL_BRIGHTNESS) {
        ++s.brightness;
        s.percent = value;
    } else assert(op == XIAOTAI_SPI_PANEL_RESET && !value);
    return 0;
}

static int quad_submit(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_rect_t *r, const uint8_t *color,
                       uint32_t bytes, xiaotai_spi_panel_done_t done, void *ctx)
{
    int x0 = r->x, y0 = r->y, x1 = x0 + r->width, y1 = y0 + r->height;
    assert(color && y1 > y0 && y1 - y0 <= 16);
    if (s.clearing) {
        static const uint8_t black[4096];
        const size_t bytes = (size_t)(x1 - x0) * (y1 - y0) * 2u;
        assert(y0 == s.bottom && !x0 && x1 == (s.gap_x ? 368 : 480));
        assert(bytes <= sizeof black && !memcmp(color, black, bytes));
    }
    s.first = x0 + s.gap_x;
    s.last = x1 + s.gap_x - 1;
    s.bottom = y1;
    ++s.draws;
    return fake_submit(p, r, color, bytes, done, ctx);
}

uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { (void)bus; return 400000; }
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address)
{
    assert(bus == s_bus);
    ++s.probes;
    s.address = address;
    return s.probe;
}
xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev)
{
    (void)hz;
    assert(bus == s_bus && address == s.address);
    if (s.add != XIAOTAI_OK) return s.add;
    ++s.device;
    *out_dev = &s_token;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev)
{
    assert(bus == s_bus && dev == &s_token && s.device == 1);
    ++s.removes;
    --s.device;
    return s.remove; /* the bus takes ownership even on deferred retirement */
}
xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms)
{
    (void)bus; (void)dev; (void)timeout_ms;
    assert(tx_size <= sizeof s.sent);
    memcpy(s.sent, tx, tx_size);
    s.sent_size = tx_size;
    ++s.writes;
    return s.write;
}
xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)bus; (void)dev; (void)timeout_ms;
    assert(tx_size <= sizeof s.reg && rx_size <= sizeof s.report);
    memcpy(s.reg, tx, tx_size);
    s.reg_size = tx_size;
    s.read_size = rx_size;
    ++s.reads;
    if (s.read == XIAOTAI_OK) memcpy(rx, s.report, rx_size);
    return s.read;
}

static const xiaotai_display_co5300_config_t square = {
    .spi_host = 1, .data_pins = {1, 2, 3, 4}, .cs_pin = 5, .reset_pin = -1, .hz = 40000000,
    .width = 480, .height = 480, .transfer_pixels = 480 * 16, .touch_bus = (xiaotai_i2c_bus_t *)(void *)&s_token,
};

/* 368 x 448 glass 16 columns into the frame, CST820, no brightness control. */
static xiaotai_display_co5300_config_t portrait(void)
{
    xiaotai_display_co5300_config_t c = square;
    c.width = 368;
    c.height = 448;
    c.transfer_pixels = 368 * 16;
    c.gap_x = 16;
    c.touch_address = 0x15;
    c.touch_cst820 = c.switch_only = true;
    return c;
}

static const xiaotai_display_t *create(const xiaotai_display_co5300_config_t *c)
{
    const xiaotai_display_t *d = NULL;
    memset(&s, 0, sizeof s);
    int rc = xiaotai_display_co5300_create(c, &d);
    assert(rc == XIAOTAI_OK && d);
    return d;
}

static bool touched(const xiaotai_display_t *d, unsigned x, unsigned y)
{
    xiaotai_touch_point_t point = {0};
    size_t count = 9;
    int rc = d->read_touch(d->self, &point, 1, &count);
    assert(rc == XIAOTAI_OK && count <= 1);
    return count && point.x == x && point.y == y;
}

static bool untouched(const xiaotai_display_t *d)
{
    xiaotai_touch_point_t point;
    size_t count = 9;
    return d->read_touch(d->self, &point, 1, &count) == XIAOTAI_OK && !count;
}

static bool released(void) { return !s.spi && !s.io && !s.panel && !s.device; }

static void test_default_panel_is_unchanged(void)
{
    const xiaotai_display_t *d = create(&square);
    assert(d->desc.flags & XIAOTAI_DISPLAY_DIMMABLE);
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    assert(!s.gap_calls && s.draws == 480 / 4 && s.first == 0 && s.last == 479 && s.on);
    test_dma_lifetime(d, true);
    assert(s.address == 0x5a && !s.writes); /* CST92xx needs no wake-up write */
    rc = d->set_backlight(d->self, 65);
    assert(rc == XIAOTAI_OK && s.brightness == 1 && s.percent == 65);
    memcpy(s.report, "\x06\x1d\x1c\xf1\x00\x01\xab", 7);
    bool touch_matches = touched(d, 0x1df, 0x1c1);
    assert(touch_matches == true);
    assert(s.reg_size == 2 && s.reg[0] == 0xd0 && !s.reg[1] && s.read_size == 7);
    assert(s.writes == 1 && s.sent_size == 3 && !memcmp(s.sent, "\xd0\x00\xab", 3));
    s.report[6] = 0;
    touch_matches = untouched(d);
    assert(touch_matches);
    s.write = XIAOTAI_FAIL; /* an unacknowledged report is an error */
    xiaotai_touch_point_t point;
    size_t count = 9;
    rc = d->read_touch(d->self, &point, 1, &count);
    assert(rc == XIAOTAI_FAIL && !count);
}

static void test_offset_glass(void)
{
    const xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    assert(d->desc.width == 368 && d->desc.height == 448);
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    assert(s.gap_calls == 1 && s.gap_x == 16 && !s.gap_y);
    assert(s.draws == 448 / 4 && s.first == 16 && s.last == 383 && s.bottom == 448);
    test_dma_lifetime(d, true);
    static const uint16_t pixels[4];
    xiaotai_rect_t corner = {366, 446, 2, 2};
    rc = d->present(d->self, &corner, pixels);
    assert(rc == XIAOTAI_OK && s.first == 382 && s.last == 383);
    corner.x = 368; /* the offset does not widen the frame */
    rc = d->present(d->self, &corner, pixels);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
}

static void test_switch_only(void)
{
    const xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    assert(!(d->desc.flags & XIAOTAI_DISPLAY_DIMMABLE));
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    for (int i = 0; i < 3; ++i) {
        rc = d->set_backlight(d->self, 0);
        assert(rc == XIAOTAI_OK && !s.on);
        rc = d->set_backlight(d->self, 1);
        assert(rc == XIAOTAI_OK && s.on);
    }
    rc = d->set_backlight(d->self, 101);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    assert(!s.brightness);
}

static void test_cst820(void)
{
    xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    assert(s.address == 0x15 && s.writes == 1 && s.sent_size == 2 && s.sent[0] == 0xfe && s.sent[1] == 1);
    /* High nibbles carry the event and the finger, not the position. */
    memcpy(s.report, "\x01\x81\x6f\x11\xbf", 5);
    bool touch_matches = touched(d, 367, 447);
    assert(touch_matches);
    assert(s.reg_size == 1 && s.reg[0] == 0x02 && s.read_size == 5 && s.writes == 1); /* not acknowledged */
    s.report[2] = 0x70; /* x 368 is off the glass */
    touch_matches = untouched(d);
    assert(touch_matches);
    memset(s.report, 0, sizeof s.report);
    touch_matches = untouched(d);
    assert(touch_matches);
    xiaotai_touch_point_t point;
    size_t count = 9;
    s.read = XIAOTAI_ERR_TIMEOUT;
    rc = d->read_touch(d->self, &point, 1, &count);
    assert(rc == XIAOTAI_ERR_TIMEOUT && !count);

    c.touch_mirror_x = c.touch_mirror_y = true;
    d = create(&c);
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK);
    memcpy(s.report, "\x01\x00\x01\x00\x02", 5);
    touch_matches = touched(d, 366, 445);
    assert(touch_matches);
}

static void test_failed_open_releases_everything(void)
{
    const xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    s.probe = XIAOTAI_ERR_NOT_FOUND;
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_NOT_FOUND && released());
    s.probe = XIAOTAI_OK;
    s.write = XIAOTAI_FAIL; /* the controller answers but refuses to stay awake */
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_FAIL && released());
    s.write = XIAOTAI_OK;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK && s.device == 1 && s.on);
}

static void test_rejected_configurations(void)
{
    const xiaotai_display_t *d;
    xiaotai_display_co5300_config_t c = portrait();
    c.gap_x = 15;
    int rc = xiaotai_display_co5300_create(&c, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    c.gap_x = 65534;
    rc = xiaotai_display_co5300_create(&c, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    c.gap_x = 65536 - 368;
    rc = xiaotai_display_co5300_create(&c, &d);
    assert(rc == XIAOTAI_OK);
    c = portrait();
    c.touch_address = 0; /* no default: 0 means the CST92xx address */
    rc = xiaotai_display_co5300_create(&c, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    c.touch_address = 0x5a;
    rc = xiaotai_display_co5300_create(&c, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
    c = portrait();
    c.touch_bus = NULL;
    rc = xiaotai_display_co5300_create(&c, &d);
    assert(rc == XIAOTAI_ERR_INVALID_ARG);
}

static void test_clear_timeout(void)
{
    const xiaotai_display_t *d = create(&square);
    const size_t baseline = s_block_count;
    dma.hold = true;
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(s.dma_bytes && s.dma_bytes <= 4096);
    assert(dma.pending && !s.on && s.spi == 1 && s.io == 1 && s.panel == 1);
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_TIMEOUT && s.draws == 1 && s.spi == 1);
    assert(s_block_count == baseline + 1 && *(const uint16_t *)dma.pending == 0);
    dma_complete();
    dma.hold = false;
    s.fail_io_del = true;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_FAIL && !s.panel && s.io == 1 && s.spi == 1);
    s.fail_io_del = false;
    s.fail_dma = true;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_NO_MEM && released() && s_block_count == baseline);
    s.fail_dma = false;
    s.probe = XIAOTAI_ERR_NOT_FOUND;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_NOT_FOUND && released());
    assert(s_block_count == baseline);
    s.probe = XIAOTAI_OK;
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_OK && s.on && s.device == 1);
}

typedef struct {
    const xiaotai_display_t *display;
    xiaotai_err_t touch_error, result;
    bool borrowed, release, stall;
    int calls;
} binding_t;

static const xiaotai_rect_t patch = {0, 0, 2, 2};
static const uint16_t pixels[] = {1, 2, 3, 4};

static void check_no_poll(const xiaotai_display_t *d)
{
    const int reads = s.reads, writes = s.writes;
    xiaotai_touch_point_t point;
    size_t count = 9;
    int rc = d->read_touch(d->self, &point, 1, &count);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    assert(!count && reads == s.reads && writes == s.writes);
}

static xiaotai_err_t bind_panel(void *ctx, const xiaotai_display_handles_t *h, bool *released_handles)
{
    binding_t *b = ctx;
    const xiaotai_display_t *d = b->display;
    ++b->calls;
    assert(h->panel == &s_token && h->panel_io == dma.io && !h->touch && h->touch_error == b->touch_error);
    assert(s.spi == 1 && s.io == 1 && s.panel == 1 && s.device == (d->desc.touch && !b->touch_error));
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_BUSY);
    rc = d->open_bound(d->self, bind_panel, b);
    assert(rc == XIAOTAI_ERR_BUSY);
    if (!b->borrowed) {
        assert(s.on && s.draws == d->desc.height / 4 && s.bottom == d->desc.height);
        rc = d->set_backlight(d->self, 0);
        assert(rc == XIAOTAI_ERR_INVALID_STATE && s.on);
        if (d->desc.touch) check_no_poll(d);
    }
    if (b->stall) dma.hold_at = dma.submissions + 1;
    const int draws = s.draws;
    const xiaotai_err_t err = d->present(d->self, &patch, pixels);
    assert(err == (b->stall ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK) && s.draws == draws + 1);
    assert(!*released_handles);
    *released_handles = b->release;
    return b->stall ? err : b->result;
}

static void test_degraded_binding(void)
{
    const xiaotai_display_co5300_config_t configs[] = {square, portrait(), portrait()};
    for (unsigned i = 0; i < 3; ++i) {
        const xiaotai_display_t *d = create(&configs[i]);
        assert(d->open_bound);
        if (i == 0) s.probe = XIAOTAI_ERR_NOT_FOUND;
        if (i == 1) s.add = XIAOTAI_ERR_NO_MEM;
        if (i == 2) s.write = XIAOTAI_ERR_TIMEOUT;
        binding_t b = {.display = d, .touch_error = i == 0 ? s.probe : i == 1 ? s.add : s.write};
        int rc = d->open_bound(d->self, bind_panel, &b);
        assert(rc == XIAOTAI_OK && b.calls == 1);
        assert(d->desc.touch && d->read_touch && s.removes == (i == 2) && s.writes == (i == 2));
        assert(s.first == configs[i].gap_x);
        check_no_poll(d);
        s.probe = s.add = s.write = XIAOTAI_OK;
        xiaotai_display_handles_t out = {.panel = &s, .touch_error = XIAOTAI_FAIL};
        rc = d->open(d->self, &out);
        assert(rc == b.touch_error && out.panel == &s && out.touch_error == XIAOTAI_FAIL);
        b.borrowed = true;
        b.result = XIAOTAI_FAIL;
        b.release = true;
        rc = d->open_bound(d->self, bind_panel, &b);
        assert(rc == XIAOTAI_FAIL);
        b.result = XIAOTAI_OK;
        rc = d->open_bound(d->self, bind_panel, &b);
        assert(rc == XIAOTAI_OK && b.calls == 3);
        assert(s.probes == 1 && !s.device && s.removes == (i == 2));
        rc = d->set_backlight(d->self, 0);
        assert(rc == XIAOTAI_OK && !s.on);
        rc = d->present(d->self, &patch, pixels);
        assert(rc == XIAOTAI_OK);
        check_no_poll(d);
    }
}

static void test_binding_rollback(void)
{
    const xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    const size_t baseline = s_block_count;
    binding_t b = {.display = d, .result = XIAOTAI_FAIL, .release = true};
    int rc = d->open_bound(d->self, NULL, NULL);
    assert(rc == XIAOTAI_ERR_INVALID_ARG && released());
    dma.reject = true;
    rc = d->open_bound(d->self, bind_panel, &b);
    assert(rc == XIAOTAI_FAIL && !b.calls && released());
    dma.reject = false;
    for (int i = 0; i < 100; ++i) {
        b.touch_error = s.write = i % 2 ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
        rc = d->open_bound(d->self, bind_panel, &b);
        assert(rc == XIAOTAI_FAIL && released());
        assert(s_block_count == baseline && s.removes == i + 1);
    }
    b.touch_error = s.write = b.result = XIAOTAI_OK;
    rc = d->open_bound(d->self, bind_panel, &b);
    assert(rc == XIAOTAI_OK && b.calls == 101);
    b.borrowed = true;
    b.release = false;
    b.result = XIAOTAI_FAIL;
    rc = d->open_bound(d->self, bind_panel, &b);
    assert(rc == XIAOTAI_FAIL);
    xiaotai_display_handles_t h = {0};
    rc = d->open(d->self, &h);
    assert(rc == XIAOTAI_OK && h.panel && !h.touch && !h.touch_error);
    bool touch_matches = untouched(d);
    assert(touch_matches && s.reads == 1 && s.device == 1 && s.probes == 101);

    xiaotai_display_co5300_config_t bare = square;
    bare.touch_bus = NULL;
    d = create(&bare);
    b = (binding_t){.display = d};
    rc = d->open_bound(d->self, bind_panel, &b);
    assert(rc == XIAOTAI_OK && b.calls == 1);
    assert(!d->desc.touch && !d->read_touch && !s.probes);
}

static void check_retained(binding_t *b)
{
    const xiaotai_display_t *d = b->display;
    const int calls = b->calls;
    int rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_BUSY);
    rc = d->open_bound(d->self, bind_panel, b);
    assert(rc == XIAOTAI_ERR_BUSY && b->calls == calls);
    rc = d->present(d->self, &patch, pixels);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    rc = d->set_backlight(d->self, 0);
    assert(rc == XIAOTAI_ERR_INVALID_STATE);
    check_no_poll(d);
}

static void test_binding_quarantine(void)
{
    const xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    binding_t b = {.display = d};
    s.write = XIAOTAI_ERR_TIMEOUT;
    s.remove = XIAOTAI_FAIL;
    int rc = d->open_bound(d->self, bind_panel, &b);
    assert(rc != XIAOTAI_OK && !b.calls && s.removes == 1);
    check_retained(&b);
    assert(s.removes == 1 && released());

    d = create(&square);
    b = (binding_t){.display = d, .result = XIAOTAI_FAIL};
    rc = d->open_bound(d->self, bind_panel, &b);
    assert(rc == XIAOTAI_FAIL && b.calls == 1);
    check_retained(&b);
    assert(s.spi && s.io && s.panel && s.device);

    d = create(&square);
    b = (binding_t){.display = d, .result = XIAOTAI_FAIL, .release = true};
    s.fail_io_del = true;
    rc = d->open_bound(d->self, bind_panel, &b);
    assert(rc == XIAOTAI_FAIL && b.calls == 1);
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_FAIL);
    assert(s.spi && s.io && !s.panel && !s.device);
    s.fail_io_del = false;
    rc = d->open(d->self, NULL);
    assert(!rc && s.panel && s.device);

    d = create(&square);
    b = (binding_t){.display = d, .release = true, .stall = true};
    rc = d->open_bound(d->self, bind_panel, &b);
    assert(rc == XIAOTAI_ERR_TIMEOUT && b.calls == 1);
    rc = d->open(d->self, NULL);
    assert(rc == XIAOTAI_ERR_TIMEOUT);
    assert(s.spi && s.io && s.panel && s.device && dma.pending && dma.pending != pixels);
    assert(!memcmp(dma.pending, pixels, sizeof pixels));
    dma_complete();
    rc = d->open(d->self, NULL);
    assert(!rc && !dma.pending);
    assert(s.spi && s.io && s.panel && s.device);
}

int main(void)
{
    const xiaotai_display_co5300_command_t init = {.command = 1};
    xiaotai_display_co5300_config_t config = square;
    config.init = &init;
    config.init_count = 1;
    const xiaotai_display_t *display = NULL;
    config.transfer_pixels = UINT32_MAX;
    int rc = xiaotai_display_co5300_create(&config, &display);
    assert(rc == XIAOTAI_ERR_INVALID_SIZE && !display);
    panel_ops.open_panel = quad_open;
    panel_ops.close_panel = quad_close;
    panel_ops.control = quad_control;
    panel_ops.submit = quad_submit;
    static const uint8_t color = 0x55;
    static const xiaotai_display_co5300_command_t seq[] = {
        {.command = 0x3a, .size = 1, .data = &color}, {.command = 0x11, .delay_ms = 120},
    };
    config = portrait();
    config.init = seq;
    config.init_count = 2;
    panel_ops.init = quad_init;
    display = create(&config);
    rc = display->open(display->self, NULL);
    assert(!rc && s.on);
    panel_ops.init = fake_init;
    test_clear_timeout();
    test_default_panel_is_unchanged();
    test_offset_glass();
    test_switch_only();
    test_cst820();
    test_failed_open_releases_everything();
    test_rejected_configurations();
    test_degraded_binding();
    test_binding_rollback();
    test_binding_quarantine();
    while (s_block_count) free(s_blocks[--s_block_count]);
    return 0;
}
