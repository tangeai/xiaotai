// SPDX-License-Identifier: MIT
/* LCKFB ESP32-S3 board (立创·实战派) as a 3.0 board table
 * (xiaotai/board_ops.h): the 320 x 240 ST7789 LCD on SPI3 with its FT5x06
 * touch on I2C0, the BOOT key (GPIO0, active low) and the chip's own Wi-Fi,
 * driven by the network engine (net/). Facts: board.json; pins as on the 2.x
 * board.
 *
 * The panel's chip select, the speaker amplifier and the camera supply sit on
 * a PCA9557 I/O expander (I2C0, 0x19): IO0 panel CS (low selects), IO1
 * amplifier (high on), IO2 camera supply (low on). The panel is the only
 * device on its SPI bus, so the board selects it once and keeps it selected;
 * the amplifier and the camera stay off. The audio codecs (ES7210 microphones,
 * ES8311 speaker) and the DVP camera are not in this table yet. */
#include <stdio.h>

#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/display_st7789.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/network_wifi.h"

#define EXPANDER_ADDRESS 0x19
#define EXPANDER_OUTPUT 0x01
#define EXPANDER_CONFIG 0x03
/* Outputs: IO0 low (panel selected), IO1 low (amplifier off), IO2 high
 * (camera off). Directions: IO0..IO2 outputs, the rest inputs as at reset. */
#define EXPANDER_LEVELS 0x04
#define EXPANDER_DIRECTIONS 0xf8

static xiaotai_i2c_bus_t *s_i2c;
static const xiaotai_display_t *s_display;
static const xiaotai_network_t *s_network;
static const xiaotai_input_t *s_key;

static xiaotai_err_t expander(void)
{
    /* Levels before directions, so no pin glitches when it turns to output. */
    const uint8_t levels[] = {EXPANDER_OUTPUT, EXPANDER_LEVELS};
    const uint8_t directions[] = {EXPANDER_CONFIG, EXPANDER_DIRECTIONS};
    xiaotai_err_t err = xiaotai_i2c_bus_write(s_i2c, EXPANDER_ADDRESS, levels, sizeof(levels));
    if (err == XIAOTAI_OK) err = xiaotai_i2c_bus_write(s_i2c, EXPANDER_ADDRESS, directions, sizeof(directions));
    return err;
}

static xiaotai_err_t init(void *ctx)
{
    (void)ctx;
    const xiaotai_i2c_bus_config_t i2c = {.port = 0, .sda_pin = 1, .scl_pin = 2, .hz = 100000, .pullup = true};
    xiaotai_err_t err = xiaotai_i2c_bus_open(&i2c, &s_i2c);
    if (err == XIAOTAI_OK) err = expander();
    if (err != XIAOTAI_OK) return err;
    const xiaotai_button_gpio_config_t key = {.pin = 0, .active_low = true, .pullup = true, .role = "main",
                                              .debounce_ms = 50};
    err = xiaotai_button_gpio_create(&key, &s_key);
    if (err != XIAOTAI_OK) return err;
    const xiaotai_display_st7789_config_t display = {
        .spi_host = 2, /* SPI3 */
        .sclk_pin = 41, .mosi_pin = 40, .cs_pin = -1, .dc_pin = 39, .reset_pin = -1, .hz = 80000000, .spi_mode = 2,
        .native_width = 240, .native_height = 320,
        .invert = true, .swap_xy = true, .mirror_x = true,
        .transfer_pixels = 320 * 10,
        /* Timer and channel 0: the 2.x board kept 1 for the camera's clock. */
        .backlight_pin = 42, .backlight_active_low = true, .backlight_hz = 5000,
        .backlight_timer = 0, .backlight_channel = 0,
        /* The controller reports the native frame turned: mirror x, then swap. */
        .touch_bus = s_i2c, .touch_reset_pin = -1,
        .touch_mirror_x = true, .touch_swap_xy = true,
    };
    err = xiaotai_display_st7789_create(&display, &s_display);
    if (err != XIAOTAI_OK) return err;
    /* No launcher on this board: the network comes from the device's own store. */
    const xiaotai_network_wifi_config_t network = {
        .provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,
    };
    return xiaotai_network_wifi_create(&network, &s_network);
}

static const xiaotai_input_t *input(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? s_key : NULL;
}

static const xiaotai_network_t *network(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? s_network : NULL;
}

static const xiaotai_display_t *display(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? s_display : NULL;
}

static void report(void *ctx, xiaotai_hal_write_fn_t write, void *write_ctx)
{
    (void)ctx;
    write(write_ctx, "board lckfb-szpi-esp32s3-v3 (ESP32-S3, 16 MB flash, 8 MB PSRAM)");
    char line[160];
    int at = snprintf(line, sizeof(line), "i2c0 (sda 1, scl 2, 100 kHz) answers at:");
    for (unsigned address = 0x08; address < 0x78 && at > 0 && (size_t)at < sizeof(line) - 6; ++address)
        if (xiaotai_i2c_bus_probe(s_i2c, (uint8_t)address) == XIAOTAI_OK)
            at += snprintf(line + at, sizeof(line) - (size_t)at, " 0x%02x", address);
    write(write_ctx, line);
    xiaotai_display_st7789_report(s_display, write, write_ctx);
    xiaotai_network_wifi_report(s_network, write, write_ctx);
    xiaotai_button_gpio_report(s_key, write, write_ctx);
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "lckfb-szpi-esp32s3-v3", .revision = "1.0.1",
                 .profile_model = "LCKFB-SZPI-ESP32S3-V1.0.1", .profile_chip = "ESP32-S3"},
    .init = init,
    .display = display,
    .network = network,
    .input = input,
    .report = report,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }
