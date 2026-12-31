// SPDX-License-Identifier: MIT
#include "panel_internal.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#ifdef PANEL_CO5300
#include "esp_lcd_co5300.h"
#endif
#ifdef PANEL_ST7796
#include "esp_lcd_st7796.h"
#endif
#include <limits.h>
#include <string.h>
#include "xiaotai/port/mem.h"

/* Each claimed controller has one transfer task. Only one of staging and
 * pending owns memory; pending must not be reused until the SPI queue drains. */
typedef struct {
    uint8_t *staging, *pending;
    size_t capacity;
} panel_dma_t;

static panel_dma_t dma[BUS_PORTS];

static int translate(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return 0;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    case ESP_ERR_INVALID_RESPONSE: return XIAOTAI_ERR_INVALID_RESPONSE;
    case ESP_ERR_NOT_FOUND: return XIAOTAI_ERR_NOT_FOUND;
    case ESP_ERR_NOT_SUPPORTED: return XIAOTAI_ERR_NOT_SUPPORTED;
    default: return XIAOTAI_FAIL;
    }
}

int panel_hw_check(const xiaotai_spi_panel_t *p)
{
    const xiaotai_spi_panel_config_t *c = &p->cfg;
    if (c->controller < SPI2_HOST || c->controller >= SPI_HOST_MAX) return XIAOTAI_ERR_NOT_FOUND;
    for (unsigned i = 0; i < PANEL_PINS; ++i) {
        if (p->pins[i] != UINT32_MAX && !GPIO_IS_VALID_OUTPUT_GPIO((int)p->pins[i]))
            return XIAOTAI_ERR_NOT_FOUND;
    }
#ifndef PANEL_CO5300
    if (c->profile == XIAOTAI_SPI_PANEL_CO5300) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
#ifndef PANEL_ST7796
    if (c->profile == XIAOTAI_SPI_PANEL_ST7796) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    /* Driver computes the transfer size in bits using a signed int. */
    if (c->max_bytes > INT_MAX / 8 || c->hz < 1000000) return XIAOTAI_ERR_NOT_SUPPORTED;
    return 0;
}

static bool color_done(esp_lcd_panel_io_handle_t io, esp_lcd_panel_io_event_data_t *event, void *arg)
{
    (void)io;
    (void)event;
    xiaotai_spi_panel_t *p = arg;
    xiaotai_signal_give_from_isr(&p->irq);
    return false;
}

/* IDF 6.1 SPI tx_param acquires the device (applying CPOL) and reaps
 * queued transactions before testing whether there is anything to send.
 * -1 and zero bytes generate no clocks or commands. */
static esp_err_t fence(xiaotai_spi_panel_t *p)
{
    return esp_lcd_panel_io_tx_param(p->io, -1, NULL, 0);
}

static int create_device(xiaotai_spi_panel_t *p, esp_lcd_panel_handle_t *device)
{
    esp_lcd_panel_dev_config_t dev = {
        .reset_gpio_num = (int)p->cfg.reset,
        .rgb_ele_order = p->cfg.flags & XIAOTAI_SPI_PANEL_BGR ? LCD_RGB_ELEMENT_ORDER_BGR : LCD_RGB_ELEMENT_ORDER_RGB,
        .bits_per_pixel = 16,
    };
    switch (p->cfg.profile) {
#ifdef PANEL_CO5300
    case XIAOTAI_SPI_PANEL_CO5300: {
        /* Keep the power and sleep-out settings of the 2.2 profile,
         * omitting DISPON. The first draw programs the complete window. */
        static const uint8_t zero = 0, mode = 0x80, light = 0x20, full = 0xff;
        static const co5300_lcd_init_cmd_t dark_start[] = {
            {0xfe, &zero, 1, 0}, {0xc4, &mode, 1, 0}, {0x35, NULL, 0, 10},
            {0x53, &light, 1, 10}, {0x51, &full, 1, 10}, {0x63, &full, 1, 10}, {0x11, NULL, 0, 60},
        };
        co5300_vendor_config_t vendor = {
            .init_cmds = dark_start, .init_cmds_size = sizeof(dark_start) / sizeof(*dark_start),
            .flags.use_qspi_interface = true,
        };
        dev.vendor_config = &vendor;
        return esp_lcd_new_panel_co5300(p->io, &dev, device);
    }
#endif
#ifdef PANEL_ST7796
    case XIAOTAI_SPI_PANEL_ST7796: return esp_lcd_new_panel_st7796(p->io, &dev, device);
#endif
    default: return esp_lcd_new_panel_st7789(p->io, &dev, device);
    }
}

int panel_hw_open(xiaotai_spi_panel_t *p)
{
    const xiaotai_spi_panel_config_t *c = &p->cfg;
    const bool quad = c->profile == XIAOTAI_SPI_PANEL_CO5300;
    const spi_bus_config_t bus = {
        .sclk_io_num = (int)c->sclk, .data0_io_num = (int)c->data[0], .data1_io_num = (int)c->data[1],
        .data2_io_num = (int)c->data[2], .data3_io_num = (int)c->data[3],
        .max_transfer_sz = (int)c->max_bytes,
    };
    esp_err_t err = spi_bus_initialize(c->controller, &bus, SPI_DMA_CH_AUTO);
    if (err) return err == ESP_ERR_INVALID_STATE ? XIAOTAI_ERR_BUSY : translate(err);
    p->bus_ready = true;
    /* Only request exact divisors available on the supported controllers. */
    unsigned hz = 80000000;
    while (hz > c->hz) hz /= 2;
    const esp_lcd_panel_io_spi_config_t cfg = {
        .cs_gpio_num = (int)c->cs, .dc_gpio_num = (int)c->dc, .spi_mode = c->mode, .pclk_hz = hz,
        .trans_queue_depth = 10, .on_color_trans_done = color_done, .user_ctx = p,
        .lcd_cmd_bits = quad ? 32 : 8, .lcd_param_bits = 8, .flags.quad_mode = quad,
    };
    esp_lcd_panel_io_handle_t io = NULL;
    err = esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)c->controller, &cfg, &io);
    if (err) return translate(err);
    p->io = io;
    esp_lcd_panel_handle_t device = NULL;
    err = create_device(p, &device);
    if (err) return translate(err);
    p->device = device;
    return translate(fence(p));
}

static esp_err_t command(xiaotai_spi_panel_t *p, uint8_t cmd, const uint8_t *params, uint8_t n)
{
    int wire = p->cfg.profile == XIAOTAI_SPI_PANEL_CO5300 ? 0x02000000 | ((int)cmd << 8) : cmd;
    return esp_lcd_panel_io_tx_param(p->io, wire, params, n);
}

static int pause_ms(bus_budget b, uint32_t delay)
{
    if (delay >= remaining(b)) return XIAOTAI_ERR_TIMEOUT;
    if (delay) xiaotai_delay_ms(delay);
    return expired(b) ? XIAOTAI_ERR_TIMEOUT : 0;
}

int panel_hw_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, bus_budget b)
{
    switch (op) {
    case XIAOTAI_SPI_PANEL_RESET:
        return translate(esp_lcd_panel_reset(p->device));
    case XIAOTAI_SPI_PANEL_DISPLAY:
        return translate(esp_lcd_panel_disp_on_off(p->device, value != 0));
    case XIAOTAI_SPI_PANEL_SLEEP: {
        /* Standard sleep preserves custom configuration, unlike deep standby. */
        esp_err_t err = command(p, value ? 0x10 : 0x11, NULL, 0);
        return err ? translate(err) : pause_ms(b, 120);
    }
#ifdef PANEL_CO5300
    case XIAOTAI_SPI_PANEL_BRIGHTNESS:
        return translate(esp_lcd_panel_co5300_set_brightness(p->device, (uint8_t)value));
#endif
    default: return XIAOTAI_ERR_NOT_SUPPORTED;
    }
}

int panel_hw_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *cmds, uint32_t count, bus_budget b)
{
    esp_err_t err = ESP_OK;
    if (!count) {
        if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
        err = esp_lcd_panel_init(p->device);
        if (err) return translate(err);
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
        err = command(p, cmds[i].command, cmds[i].params, cmds[i].bytes);
        if (err) return translate(err);
        int delay = pause_ms(b, cmds[i].delay_ms);
        if (delay) return delay;
    }
    const uint32_t f = p->cfg.flags;
    if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
    err = esp_lcd_panel_invert_color(p->device, f & XIAOTAI_SPI_PANEL_INVERT);
    if (err) return translate(err);
    if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
    err = esp_lcd_panel_swap_xy(p->device, f & XIAOTAI_SPI_PANEL_SWAP_XY);
    if (err) return translate(err);
    if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
    err = esp_lcd_panel_mirror(p->device, f & XIAOTAI_SPI_PANEL_MIRROR_X, f & XIAOTAI_SPI_PANEL_MIRROR_Y);
    if (err) return translate(err);
    if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
    err = esp_lcd_panel_set_gap(p->device, (int)p->cfg.gap_x, 0);
    if (err) return translate(err);
    if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;
    err = esp_lcd_panel_disp_on_off(p->device, false);
    if (err) return translate(err);
    return !remaining(b) ? XIAOTAI_ERR_TIMEOUT : 0;
}

int panel_hw_draw(xiaotai_spi_panel_t *p)
{
    const xiaotai_spi_panel_rect_t r = p->area;
    panel_dma_t *buf = &dma[p->cfg.controller];
    if (buf->pending) {
        esp_err_t err = fence(p);
        if (err) return translate(err);
        xiaotai_mem_free(buf->pending);
        buf->pending = NULL;
    }
    const size_t bytes = 2U * r.width * r.height;
    if (bytes > buf->capacity) {
        /* Release the smaller strip first to avoid doubling peak DMA RAM. */
        xiaotai_mem_free(buf->staging);
        buf->staging = xiaotai_mem_alloc(XIAOTAI_MEM_DMA, bytes);
        buf->capacity = buf->staging ? bytes : 0;
        if (!buf->staging) return XIAOTAI_ERR_NO_MEM;
    }
    memcpy(buf->staging, p->pixels, bytes);
    (void)xiaotai_signal_take(&p->irq, 0);
    esp_err_t err = esp_lcd_panel_draw_bitmap(p->device, r.x, r.y, r.x + r.width, r.y + r.height, buf->staging);
    if (!err) (void)xiaotai_signal_take(&p->irq, 20);
    /* Reap even after a partial enqueue. Do not trust a duplicate ISR. */
    for (unsigned attempt = 0; ; ++attempt) {
        esp_err_t drain = fence(p);
        if (!drain) break;
        if (!err) err = drain;
        if (attempt == 3) {
            *buf = (panel_dma_t){.pending = buf->staging};
            return translate(err);
        }
        xiaotai_delay_ms(1);
    }
    return translate(err);
}

int panel_hw_close(xiaotai_spi_panel_t *p, bus_budget b)
{
    esp_err_t err;
    if (p->device) {
        err = esp_lcd_panel_del(p->device);
        if (err) return translate(err);
        p->device = NULL;
    }
    if (expired(b)) return XIAOTAI_ERR_TIMEOUT;
    if (p->io) {
        err = esp_lcd_panel_io_del(p->io);
        if (err) return translate(err);
        p->io = NULL;
        panel_dma_t *buf = &dma[p->cfg.controller];
        xiaotai_mem_free(buf->staging);
        xiaotai_mem_free(buf->pending);
        *buf = (panel_dma_t){0};
    }
    if (expired(b)) return XIAOTAI_ERR_TIMEOUT;
    if (p->bus_ready) {
        err = spi_bus_free(p->cfg.controller);
        if (err) return translate(err);
        p->bus_ready = false;
    }
    return 0;
}
