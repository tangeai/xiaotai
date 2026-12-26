// SPDX-License-Identifier: MIT
/* The CO5300 part against simulated esp_lcd and I2C calls: both touch
 * protocols, the visible-glass offset, panels without brightness control,
 * and what an open() that fails half way gives back. */
#include <assert.h>
#include <stdlib.h>
#include <string.h>

#include "driver/spi_master.h"
#include "esp_lcd_co5300.h"
#include "esp_lcd_panel_ops.h"
#include "freertos/semphr.h"
#include "i2c_bus_esp.h"
#include "xiaotai/drivers/display_co5300.h"
#include "xiaotai/port/mem.h"
#include "display_dma_idf.h"

static int s_token;
static xiaotai_i2c_bus_t *const s_bus = (xiaotai_i2c_bus_t *)(void *)&s_token;

static struct {
    /* Panel */
    int gap_calls, gap_x, gap_y, draws, first, last, bottom, brightness, percent;
    bool on, fail_io_del, fail_dma;
    size_t dma_bytes;
    /* Resources held */
    int spi, io, panel, device;
    /* Touch */
    uint8_t address, sent[3], reg[2], report[7];
    size_t sent_size, reg_size, read_size;
    int writes, reads;
    xiaotai_err_t probe, write, read;
} s;

static void *s_blocks[32];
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

SemaphoreHandle_t xSemaphoreCreateBinary(void) { return &s_token; }
void vSemaphoreDelete(SemaphoreHandle_t sem) { (void)sem; }

esp_err_t spi_bus_initialize(int host, const spi_bus_config_t *config, int dma_chan)
{
    (void)host; (void)dma_chan;
    assert(config->data0_io_num == 1 && config->data3_io_num == 4);
    ++s.spi;
    return ESP_OK;
}
esp_err_t spi_bus_free(int host) { (void)host; --s.spi; return ESP_OK; }

esp_err_t esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t bus, const esp_lcd_panel_io_spi_config_t *config,
                                   esp_lcd_panel_io_handle_t *out)
{
    (void)bus;
    assert(config->flags.quad_mode);
    ++s.io;
    *out = &s_token;
    dma.config = *config;
    dma.io = *out;
    return ESP_OK;
}
esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io)
{
    assert(!dma.pending && io == dma.io && s.io == 1);
    if (s.fail_io_del) return ESP_FAIL;
    --s.io;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_co5300(const esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *config,
                                   esp_lcd_panel_handle_t *panel)
{
    (void)io;
    const co5300_vendor_config_t *vendor = config->vendor_config;
    assert(vendor->flags.use_qspi_interface);
    s.draws = 0;
    ++s.panel;
    *panel = &s_token;
    return ESP_OK;
}
esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel) { (void)panel; --s.panel; return ESP_OK; }
esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t panel) { (void)panel; return ESP_OK; }
esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel) { (void)panel; return ESP_OK; }
esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t panel, bool on) { (void)panel; s.on = on; return ESP_OK; }

esp_err_t esp_lcd_panel_set_gap(esp_lcd_panel_handle_t panel, int x_gap, int y_gap)
{
    (void)panel;
    assert(!s.draws); /* the opening clear must already land on the glass */
    ++s.gap_calls;
    s.gap_x = x_gap;
    s.gap_y = y_gap;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_co5300_set_brightness(esp_lcd_panel_handle_t panel, uint8_t percent)
{
    (void)panel;
    ++s.brightness;
    s.percent = percent;
    return ESP_OK;
}

/* Records the columns the controller is told to write, gap included. */
esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x0, int y0, int x1, int y1, const void *color)
{
    (void)panel;
    assert(color && y1 > y0 && y1 - y0 <= 16);
    s.first = x0 + s.gap_x;
    s.last = x1 + s.gap_x - 1;
    s.bottom = y1;
    ++s.draws;
    return dma_submit(color);
}

uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { (void)bus; return 400000; }
xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address)
{
    assert(bus == s_bus);
    s.address = address;
    return s.probe;
}
xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev)
{
    (void)hz;
    assert(bus == s_bus && address == s.address);
    ++s.device;
    *out_dev = &s_token;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev)
{
    (void)bus; (void)dev;
    --s.device;
    return XIAOTAI_OK;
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
    assert(xiaotai_display_co5300_create(c, &d) == XIAOTAI_OK && d);
    return d;
}

static bool touched(const xiaotai_display_t *d, unsigned x, unsigned y)
{
    xiaotai_touch_point_t point = {0};
    size_t count = 9;
    assert(d->read_touch(d->self, &point, 1, &count) == XIAOTAI_OK && count <= 1);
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
    assert(d->open(d->self, NULL) == XIAOTAI_OK);
    assert(!s.gap_calls && s.draws == 480 / 4 && s.first == 0 && s.last == 479 && s.on);
    test_dma_lifetime(d, true);
    assert(s.address == 0x5a && !s.writes); /* CST92xx needs no wake-up write */
    assert(d->set_backlight(d->self, 65) == XIAOTAI_OK && s.brightness == 1 && s.percent == 65);
    memcpy(s.report, "\x06\x1d\x1c\xf1\x00\x01\xab", 7);
    assert(touched(d, 0x1df, 0x1c1) == true);
    assert(s.reg_size == 2 && s.reg[0] == 0xd0 && !s.reg[1] && s.read_size == 7);
    assert(s.writes == 1 && s.sent_size == 3 && !memcmp(s.sent, "\xd0\x00\xab", 3));
    s.report[6] = 0;
    assert(untouched(d));
    s.write = XIAOTAI_FAIL; /* an unacknowledged report is an error */
    xiaotai_touch_point_t point;
    size_t count = 9;
    assert(d->read_touch(d->self, &point, 1, &count) == XIAOTAI_FAIL && !count);
}

static void test_offset_glass(void)
{
    const xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    assert(d->desc.width == 368 && d->desc.height == 448);
    assert(d->open(d->self, NULL) == XIAOTAI_OK);
    assert(s.gap_calls == 1 && s.gap_x == 16 && !s.gap_y);
    assert(s.draws == 448 / 4 && s.first == 16 && s.last == 383 && s.bottom == 448);
    test_dma_lifetime(d, true);
    static const uint16_t pixels[4];
    xiaotai_rect_t corner = {366, 446, 2, 2};
    assert(d->present(d->self, &corner, pixels) == XIAOTAI_OK && s.first == 382 && s.last == 383);
    corner.x = 368; /* the offset does not widen the frame */
    assert(d->present(d->self, &corner, pixels) == XIAOTAI_ERR_INVALID_ARG);
}

static void test_switch_only(void)
{
    const xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    assert(!(d->desc.flags & XIAOTAI_DISPLAY_DIMMABLE));
    assert(d->open(d->self, NULL) == XIAOTAI_OK);
    for (int i = 0; i < 3; ++i) {
        assert(d->set_backlight(d->self, 0) == XIAOTAI_OK && !s.on);
        assert(d->set_backlight(d->self, 1) == XIAOTAI_OK && s.on);
    }
    assert(d->set_backlight(d->self, 101) == XIAOTAI_ERR_INVALID_ARG);
    assert(!s.brightness);
}

static void test_cst820(void)
{
    xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    assert(d->open(d->self, NULL) == XIAOTAI_OK);
    assert(s.address == 0x15 && s.writes == 1 && s.sent_size == 2 && s.sent[0] == 0xfe && s.sent[1] == 1);
    /* High nibbles carry the event and the finger, not the position. */
    memcpy(s.report, "\x01\x81\x6f\x11\xbf", 5);
    assert(touched(d, 367, 447));
    assert(s.reg_size == 1 && s.reg[0] == 0x02 && s.read_size == 5 && s.writes == 1); /* not acknowledged */
    s.report[2] = 0x70; /* x 368 is off the glass */
    assert(untouched(d));
    memset(s.report, 0, sizeof s.report);
    assert(untouched(d));
    xiaotai_touch_point_t point;
    size_t count = 9;
    s.read = XIAOTAI_ERR_TIMEOUT;
    assert(d->read_touch(d->self, &point, 1, &count) == XIAOTAI_ERR_TIMEOUT && !count);

    c.touch_mirror_x = c.touch_mirror_y = true;
    d = create(&c);
    assert(d->open(d->self, NULL) == XIAOTAI_OK);
    memcpy(s.report, "\x01\x00\x01\x00\x02", 5);
    assert(touched(d, 366, 445));
}

static void test_failed_open_releases_everything(void)
{
    const xiaotai_display_co5300_config_t c = portrait();
    const xiaotai_display_t *d = create(&c);
    s.probe = XIAOTAI_ERR_NOT_FOUND;
    assert(d->open(d->self, NULL) == XIAOTAI_ERR_NOT_FOUND && released());
    s.probe = XIAOTAI_OK;
    s.write = XIAOTAI_FAIL; /* the controller answers but refuses to stay awake */
    assert(d->open(d->self, NULL) == XIAOTAI_FAIL && released());
    s.write = XIAOTAI_OK;
    assert(d->open(d->self, NULL) == XIAOTAI_OK && s.device == 1 && s.on);
}

static void test_rejected_configurations(void)
{
    const xiaotai_display_t *d;
    xiaotai_display_co5300_config_t c = portrait();
    c.gap_x = 15;
    assert(xiaotai_display_co5300_create(&c, &d) == XIAOTAI_ERR_INVALID_ARG);
    c.gap_x = 65534;
    assert(xiaotai_display_co5300_create(&c, &d) == XIAOTAI_ERR_INVALID_ARG);
    c.gap_x = 65536 - 368;
    assert(xiaotai_display_co5300_create(&c, &d) == XIAOTAI_OK);
    c = portrait();
    c.touch_address = 0; /* no default: 0 means the CST92xx address */
    assert(xiaotai_display_co5300_create(&c, &d) == XIAOTAI_ERR_INVALID_ARG);
    c.touch_address = 0x5a;
    assert(xiaotai_display_co5300_create(&c, &d) == XIAOTAI_ERR_INVALID_ARG);
    c = portrait();
    c.touch_bus = NULL;
    assert(xiaotai_display_co5300_create(&c, &d) == XIAOTAI_ERR_INVALID_ARG);
}

static void test_clear_timeout(void)
{
    const xiaotai_display_t *d = create(&square);
    const size_t baseline = s_block_count;
    dma.hold = true;
    assert(d->open(d->self, NULL) == XIAOTAI_ERR_TIMEOUT);
    assert(s.dma_bytes && s.dma_bytes <= 4096);
    assert(dma.pending && !s.on && s.spi == 1 && s.io == 1 && s.panel == 1);
    assert(d->open(d->self, NULL) == XIAOTAI_ERR_TIMEOUT && s.draws == 1 && s.spi == 1);
    assert(s_block_count == baseline + 1 && *(const uint16_t *)dma.pending == 0);
    dma_complete();
    dma.hold = false;
    s.fail_io_del = true;
    assert(d->open(d->self, NULL) == XIAOTAI_FAIL && !s.panel && s.io == 1 && s.spi == 1);
    s.fail_io_del = false;
    s.fail_dma = true;
    assert(d->open(d->self, NULL) == XIAOTAI_ERR_NO_MEM && released() && s_block_count == baseline);
    s.fail_dma = false;
    s.probe = XIAOTAI_ERR_NOT_FOUND;
    assert(d->open(d->self, NULL) == XIAOTAI_ERR_NOT_FOUND && released());
    assert(s_block_count == baseline);
    s.probe = XIAOTAI_OK;
    assert(d->open(d->self, NULL) == XIAOTAI_OK && s.on && s.device == 1);
}

int main(void)
{
    test_clear_timeout();
    test_default_panel_is_unchanged();
    test_offset_glass();
    test_switch_only();
    test_cst820();
    test_failed_open_releases_everything();
    test_rejected_configurations();
    while (s_block_count) free(s_blocks[--s_block_count]);
    return 0;
}
