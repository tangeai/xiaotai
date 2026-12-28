// SPDX-License-Identifier: MIT
/* End-to-end host regression test for the board table generated from
 * boards/lckfb/szpi-esp32s3/board.json, with the real PCA9557 adapter and
 * hal/drivers/esp-idf/display_st7789.c + display_spi_lcd.c: verifies
 * 2.x-matched PCA9557 IO0 (LCD_CS) power-on/SPI Mode 2 timing, that audio,
 * camera and rollback leave each other's outputs alone, and active-low GPIO42
 * fixed-level backlight drive. */
#include <assert.h>
#include "xiaotai/port/gpio.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "panel_fake.h"
#include "i2c_bus_esp.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/camera_dvp.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/network_wifi.h"

struct xiaotai_i2c_bus {
    int port;
    uint32_t hz;
};

#define EXPANDER_DEV ((uintptr_t)0x4019u)

typedef xiaotai_err_t (*board_switch_fn_t)(void *ctx, bool on);

static struct xiaotai_i2c_bus s_i2c_stub;
static board_switch_fn_t s_amp_fn;
static void *s_amp_ctx;
static board_switch_fn_t s_cam_fn;
static void *s_cam_ctx;
static xiaotai_camera_dvp_config_t s_cam_config;

static struct {
    uint8_t pca_output;
    uint8_t pca_invert;
    uint8_t pca_config;
    unsigned pca_output_writes;
    unsigned pca_config_writes;
    uint8_t pca_history[16];
    size_t pca_history_len;
    bool saw_spi_init;
    bool saw_panel_io;
    bool saw_panel_reset;
    bool saw_panel_init;
    bool saw_disp_on;
    bool fail_panel_init;
    bool fail_touch;
    unsigned touch_removes, draws;
    int gpio42_level;
    unsigned gpio42_configs;
} s_hw;

xiaotai_err_t xiaotai_i2c_bus_open(const xiaotai_i2c_bus_config_t *config, xiaotai_i2c_bus_t **out)
{
    assert(config && out && config->port == 0 && config->sda_pin == 1 && config->scl_pin == 2);
    s_i2c_stub.port = config->port;
    s_i2c_stub.hz = config->hz;
    *out = &s_i2c_stub;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *bus, uint8_t address)
{
    (void)bus;
    (void)address;
    return XIAOTAI_ERR_NOT_FOUND;
}

/* The expander, a register at a time. An output may start to drive only with
 * its level already there: LCD_CS and the camera supply high, the amplifier low. */
static xiaotai_err_t pca9557_register_write(const uint8_t *data, size_t size)
{
    assert(data && size == 2);
    if (data[0] == 0x01) {
        s_hw.pca_output = data[1];
        ++s_hw.pca_output_writes;
        assert(s_hw.pca_history_len < sizeof(s_hw.pca_history));
        s_hw.pca_history[s_hw.pca_history_len++] = data[1];
    } else if (data[0] == 0x02) {
        s_hw.pca_invert = data[1];
    } else if (data[0] == 0x03) {
        assert(data[1] == 0xffu || s_hw.pca_output == 0x05u);
        s_hw.pca_config = data[1];
        ++s_hw.pca_config_writes;
    } else {
        assert(!"unexpected PCA9557 register");
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t pca9557_register_read(const uint8_t *tx, size_t tx_size, uint8_t *rx, size_t rx_size)
{
    assert(tx && tx_size == 1 && rx && rx_size == 1 && (tx[0] == 0x01 || tx[0] == 0x03));
    *rx = tx[0] == 0x01 ? s_hw.pca_output : s_hw.pca_config;
    return XIAOTAI_OK;
}

uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *bus) { return bus ? bus->hz : 0u; }
void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *bus) { return bus; }

xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *config, const xiaotai_input_t **out)
{
    static const xiaotai_input_t stub = {0};
    (void)config;
    *out = &stub;
    return XIAOTAI_OK;
}
void xiaotai_button_gpio_report(const xiaotai_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    (void)input; (void)write; (void)ctx;
}

xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *config,
                                          const xiaotai_audio_input_t **mic, const xiaotai_audio_output_t **speaker)
{
    static const xiaotai_audio_input_t in = {0};
    static const xiaotai_audio_output_t out = {0};
    s_amp_fn = config->amp;
    s_amp_ctx = config->amp_ctx;
    *mic = &in;
    *speaker = &out;
    return XIAOTAI_OK;
}
void xiaotai_audio_es8311_report(const xiaotai_audio_input_t *mic, xiaotai_hal_write_fn_t write, void *ctx)
{
    (void)mic; (void)write; (void)ctx;
}

xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *config, const xiaotai_camera_t **out)
{
    static const xiaotai_camera_t cam = {0};
    s_cam_config = *config;
    s_cam_fn = config->power;
    s_cam_ctx = config->power_ctx;
    *out = &cam;
    return XIAOTAI_OK;
}
void xiaotai_camera_dvp_report(const xiaotai_camera_t *camera, xiaotai_hal_write_fn_t write, void *ctx)
{
    (void)camera; (void)write; (void)ctx;
}

xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *config, const xiaotai_network_t **out)
{
    static const xiaotai_network_t net = {0};
    (void)config;
    *out = &net;
    return XIAOTAI_OK;
}
void xiaotai_network_wifi_report(const xiaotai_network_t *network, xiaotai_hal_write_fn_t write, void *ctx)
{
    (void)network; (void)write; (void)ctx;
}

static int pin_open(uint32_t pin, uint32_t dir, uint32_t initial, uint32_t ms, xiaotai_gpio_t **out)
{
    assert(pin == 42 && dir == XIAOTAI_GPIO_OUTPUT && ms && initial == 1);
    ++s_hw.gpio42_configs;
    s_hw.gpio42_level = (int)initial;
    *out = (xiaotai_gpio_t *)&s_hw;
    return 0;
}

static int pin_write(xiaotai_gpio_t *p, uint32_t level, uint32_t ms)
{
    assert(p == (xiaotai_gpio_t *)&s_hw && ms);
    s_hw.gpio42_level = (int)level;
    return 0;
}

static int pin_close(xiaotai_gpio_t *p)
{
    assert(p == (xiaotai_gpio_t *)&s_hw);
    return 0;
}

const xiaotai_chip_cap_t *board_gpio_cap(void);
const xiaotai_chip_cap_t *board_gpio_cap(void)
{
    static const xiaotai_gpio_ops_t pins = {.open = pin_open, .write = pin_write, .close = pin_close};
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_GPIO, .major = 1,
        .ops_size = sizeof(pins), .ops = &pins,
    };
    return &cap;
}

static int board_open(const xiaotai_spi_panel_config_t *c, xiaotai_spi_panel_t **p, uint32_t *align)
{
    assert(s_hw.gpio42_configs == 1 && s_hw.gpio42_level == 1);
    assert(c->width == 240 && c->height == 320 && !c->gap_x);
    assert(c->max_bytes == 3200u * 2);
    assert(c->data[1] == UINT32_MAX && c->data[2] == UINT32_MAX && c->data[3] == UINT32_MAX);
    assert(c->controller == 2 && c->sclk == 41 && c->data[0] == 40);
    assert(c->mode == 2 && c->hz == 80000000 && c->cs == UINT32_MAX && c->dc == 39);
    assert(c->reset == UINT32_MAX && c->profile == XIAOTAI_SPI_PANEL_ST7789);
    assert(c->flags == (XIAOTAI_SPI_PANEL_INVERT | XIAOTAI_SPI_PANEL_SWAP_XY | XIAOTAI_SPI_PANEL_MIRROR_X));
    assert((s_hw.pca_output & 1u) == 1u);
    s_hw.saw_spi_init = s_hw.saw_panel_io = true;
    return fake_open(c, p, align);
}

static int board_close(xiaotai_spi_panel_t *p, uint32_t ms)
{
    assert((s_hw.pca_output & 1u) == 1u);
    assert(p && ms && !dma.pending && s_hw.gpio42_level == 1);
    return fake_close(p, ms);
}

static int board_control(xiaotai_spi_panel_t *p, uint32_t op, uint32_t value, uint32_t ms)
{
    assert(p && ms && s_hw.pca_output == 0x04u);
    if (op == XIAOTAI_SPI_PANEL_RESET) {
        assert(!value && s_hw.saw_spi_init);
        s_hw.saw_panel_reset = true;
    } else {
        assert(op == XIAOTAI_SPI_PANEL_DISPLAY && value && s_hw.saw_panel_init);
        s_hw.saw_disp_on = true;
    }
    return 0;
}

static int board_init(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_cmd_t *cmds, uint32_t n, uint32_t ms)
{
    assert(p && !cmds && !n && ms && s_hw.saw_panel_reset && s_hw.pca_output == 0x04u);
    s_hw.saw_panel_init = true;
    return s_hw.fail_panel_init ? XIAOTAI_FAIL : 0;
}

static int board_submit(xiaotai_spi_panel_t *p, const xiaotai_spi_panel_rect_t *r, const uint8_t *color,
                        uint32_t bytes, xiaotai_spi_panel_done_t done, void *ctx)
{
    assert(!r->x && !r->y && r->width == 1 && r->height == 1);
    assert(s_hw.saw_disp_on && s_hw.pca_output == 0x04u && s_hw.gpio42_level == 1);
    ++s_hw.draws;
    return fake_submit(p, r, color, bytes, done, ctx);
}

const xiaotai_chip_cap_t *board_panel_query(uint32_t id);
const xiaotai_chip_cap_t *board_panel_query(uint32_t id)
{
    panel_ops.open_panel = board_open;
    panel_ops.close_panel = board_close;
    panel_ops.init = board_init;
    panel_ops.control = board_control;
    panel_ops.submit = board_submit;
    return panel_query(id);
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *config,
                                    i2c_master_dev_handle_t *out)
{
    (void)bus;
    assert(config && (config->device_address == 0x38 || config->device_address == 0x19));
    *out = (i2c_master_dev_handle_t)(config->device_address == 0x19 ? EXPANDER_DEV : (uintptr_t)0x4001u);
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev)
{
    assert((uintptr_t)dev == 0x4001u);
    ++s_hw.touch_removes;
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t tx_size,
                                      uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)dev; (void)tx; (void)tx_size; (void)timeout_ms;
    if (s_hw.fail_touch) return ESP_FAIL;
    memset(rx, 0x11, rx_size);
    return ESP_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev)
{
    const i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = address, .scl_speed_hz = hz,
    };
    i2c_master_dev_handle_t dev = NULL;
    const esp_err_t err = i2c_master_bus_add_device(xiaotai_i2c_bus_native(bus), &cfg, &dev);
    if (err != ESP_OK) return XIAOTAI_FAIL;
    *out_dev = dev;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *bus, void *dev)
{
    (void)bus;
    return i2c_master_bus_rm_device((i2c_master_dev_handle_t)dev) == ESP_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)bus;
    if ((uintptr_t)dev == EXPANDER_DEV) return pca9557_register_read(tx, tx_size, rx, rx_size);
    return i2c_master_transmit_receive((i2c_master_dev_handle_t)dev, tx, tx_size, rx, rx_size, timeout_ms) == ESP_OK
               ? XIAOTAI_OK : XIAOTAI_FAIL;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms)
{
    (void)timeout_ms;
    assert(bus == &s_i2c_stub && (uintptr_t)dev == EXPANDER_DEV);
    return pca9557_register_write(tx, tx_size);
}

static xiaotai_err_t fail_after_first_draw(void *ctx, const xiaotai_display_handles_t *h, bool *released)
{
    const xiaotai_display_t *d = ctx;
    assert(h->panel == dma.device && h->panel_io == dma.io);
    assert(h->touch_error == XIAOTAI_FAIL && !h->touch && s_hw.touch_removes == 1);
    assert(d->desc.touch && h->swap_xy && h->mirror_x && !h->mirror_y);
    const xiaotai_rect_t area = {.width = 1, .height = 1};
    const uint16_t pixel = 0;
    assert(d->present(d->self, &area, &pixel) == XIAOTAI_OK);
    assert(!dma.pending && dma.waits == 1 && !dma.cancels);
    *released = true;
    return XIAOTAI_ERR_NO_MEM;
}

int main(void)
{
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    assert(board && board->init && board->display);

    /* Phase 1: Board init must keep LCD_CS HIGH (0x05) and configure IO0..2 outputs (0xF8). */
    memset(&s_hw, 0, sizeof(s_hw));
    memset(&s_cam_config, 0xff, sizeof(s_cam_config));
    s_hw.gpio42_level = -1;
    s_hw.pca_config = 0xffu; /* as the chip powers up: all inputs, polarity inverted on IO4..7 */
    s_hw.pca_invert = 0xf0u;
    assert(board->init(NULL) == XIAOTAI_OK);
    assert(s_hw.pca_output == 0x05u && s_hw.pca_config == 0xf8u && s_hw.pca_invert == 0u);
    /* The configuration goes to all inputs first, for a restart without a power cycle. */
    assert(s_hw.pca_output_writes == 1u && s_hw.pca_config_writes == 2u);
    /* Camera reports 0° upright rotation (320x240 landscape), independent of display rotation. */
    assert(s_cam_config.width == 320 && s_cam_config.height == 240 && s_cam_config.rotation == 0);

    const xiaotai_display_t *disp = board->display(NULL, 0);
    assert(disp && disp->desc.width == 320 && disp->desc.height == 240);
    assert((disp->desc.flags & XIAOTAI_DISPLAY_DIMMABLE) == 0u);

    /* Phase 2: Failure during panel_init rolls back LCD_CS HIGH (0x05) and keeps GPIO42 OFF (1). */
    s_hw.fail_panel_init = true;
    assert(disp->open(disp->self, NULL) == XIAOTAI_FAIL);
    assert(s_hw.pca_output == 0x05u);
    assert(s_hw.gpio42_level == 1);
    assert(s_hw.gpio42_configs == 1u);

    /* A missing FT5x06 still allows first scanout. Binder failure releases CS before retry. */
    s_hw.fail_panel_init = false;
    s_hw.fail_touch = true;
    assert(disp->open_bound);
    assert(disp->open_bound(disp->self, fail_after_first_draw, (void *)disp) == XIAOTAI_ERR_NO_MEM);
    assert(s_hw.draws == 1 && s_hw.touch_removes == 1 && s_hw.pca_output == 0x05u);

    /* Phase 3: Normal open selects LCD_CS before software reset, completes ST7789 init, keeps GPIO42 OFF until set_backlight. */
    s_hw.fail_touch = false;
    s_hw.saw_spi_init = s_hw.saw_panel_io = s_hw.saw_panel_reset = s_hw.saw_panel_init = s_hw.saw_disp_on = false;
    assert(disp->open(disp->self, NULL) == XIAOTAI_OK);
    assert(s_hw.saw_spi_init && s_hw.saw_panel_io && s_hw.saw_panel_reset && s_hw.saw_panel_init && s_hw.saw_disp_on);
    assert(s_hw.pca_output == 0x04u);
    assert(s_hw.gpio42_level == 1 && s_hw.gpio42_configs == 1u);

    /* Active-low GPIO42 full ON / full OFF. */
    assert(disp->set_backlight(disp->self, 100u) == XIAOTAI_OK);
    assert(s_hw.gpio42_level == 0);
    assert(disp->set_backlight(disp->self, 0u) == XIAOTAI_OK);
    assert(s_hw.gpio42_level == 1);
    assert(disp->set_backlight(disp->self, 100u) == XIAOTAI_OK);
    assert(s_hw.gpio42_level == 0);

    /* Phase 4: Audio amplifier and camera supply toggles leave LCD_CS (bit 0, LOW = 0) alone. */
    assert(s_amp_fn && s_cam_fn);
    assert(s_amp_fn(s_amp_ctx, true) == XIAOTAI_OK && s_hw.pca_output == 0x06u);
    assert(s_cam_fn(s_cam_ctx, true) == XIAOTAI_OK && s_hw.pca_output == 0x02u);
    assert(s_amp_fn(s_amp_ctx, false) == XIAOTAI_OK && s_hw.pca_output == 0x00u);
    assert(s_cam_fn(s_cam_ctx, false) == XIAOTAI_OK && s_hw.pca_output == 0x04u);

    free(disp->self);
    return 0;
}
