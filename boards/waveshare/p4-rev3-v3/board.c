// SPDX-License-Identifier: MIT
/* Waveshare ESP32-P4-WIFI6-Touch-LCD-3.5 (chip revision 3.x) as a 3.0 board
 * table (xiaotai/board_ops.h). Brought up so far: the shared I2C bus, the
 * display (ST7796 on SPI, FT5x06 touch on the I2C bus, PWM backlight) and the
 * ES8311 codec (I2S1, speaker amplifier on GPIO53) and the network part of
 * the ESP32-C6 Wi-Fi coprocessor (ESP-Hosted over SDIO; bus, pins and reset
 * line in the firmware project's ESP-Hosted configuration). Still absent, so
 * xiaotai_hal_require() reports them: OV5647 camera and the main key. Facts:
 * board.json; pins and panel orientation as on the 2.x board. */
#include <stdio.h>

#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/drivers/coprocessor_hosted.h"
#include "xiaotai/drivers/display_st7796.h"
#include "xiaotai/drivers/i2c_bus.h"

static xiaotai_i2c_bus_t *s_i2c;
static const xiaotai_display_t *s_display;
static const xiaotai_audio_input_t *s_mic;
static const xiaotai_audio_output_t *s_speaker;
static const xiaotai_network_t *s_network;

static xiaotai_err_t init(void *ctx)
{
    (void)ctx;
    const xiaotai_i2c_bus_config_t i2c = {.port = 1, .sda_pin = 7, .scl_pin = 8, .hz = 400000, .pullup = true};
    xiaotai_err_t err = xiaotai_i2c_bus_open(&i2c, &s_i2c);
    if (err != XIAOTAI_OK) return err;
    const xiaotai_display_st7796_config_t display = {
        .spi_host = 1, /* SPI2 */
        .sclk_pin = 21, .mosi_pin = 20, .cs_pin = 23, .dc_pin = 26, .reset_pin = 27, .hz = 80000000,
        .native_width = 320, .native_height = 480,
        .bgr = true, .invert = true, .swap_xy = true, .mirror_x = true, .mirror_y = true,
        .transfer_pixels = 480 * 40,
        .backlight_pin = 28, .backlight_hz = 5000, .backlight_timer = 1, .backlight_channel = 1,
        .touch_bus = s_i2c, .touch_reset_pin = 29,
        .touch_mirror_y = true, .touch_swap_xy = true,
    };
    err = xiaotai_display_st7796_create(&display, &s_display);
    if (err != XIAOTAI_OK) return err;
    const xiaotai_audio_es8311_config_t audio = {
        .bus = s_i2c, .i2c_hz = 100000,
        .i2s_port = 1, .mclk_pin = 13, .bclk_pin = 12, .ws_pin = 10, .din_pin = 11, .dout_pin = 9,
        .rate_hz = 16000, .mclk_multiple = 256, .dma_descriptors = 6, .dma_frames = 240,
        .amp_pin = 53, .amp_enable_ms = 120, .mic_gain_db = 30, .group = 1,
    };
    err = xiaotai_audio_es8311_create(&audio, &s_mic, &s_speaker);
    if (err != XIAOTAI_OK) return err;
    const xiaotai_coprocessor_hosted_config_t network = {.link_timeout_ms = 10000};
    return xiaotai_coprocessor_hosted_create(&network, &s_network);
}

static const xiaotai_network_t *network(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? s_network : NULL;
}

static const xiaotai_audio_input_t *audio_input(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? s_mic : NULL;
}

static const xiaotai_audio_output_t *audio_output(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? s_speaker : NULL;
}

static const xiaotai_display_t *display(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? s_display : NULL;
}

static void report(void *ctx, xiaotai_hal_write_fn_t write, void *write_ctx)
{
    (void)ctx;
    write(write_ctx, "board waveshare-p4-rev3-v3 rev3 (ESP32-P4, 16 MB flash, 32 MB PSRAM)");
    char line[160];
    int at = snprintf(line, sizeof(line), "i2c1 (sda 7, scl 8, 400 kHz) answers at:");
    for (unsigned address = 0x08; address < 0x78 && at > 0 && (size_t)at < sizeof(line) - 6; ++address)
        if (xiaotai_i2c_bus_probe(s_i2c, (uint8_t)address) == XIAOTAI_OK)
            at += snprintf(line + at, sizeof(line) - (size_t)at, " 0x%02x", address);
    write(write_ctx, line);
    xiaotai_display_st7796_report(s_display, write, write_ctx);
    xiaotai_audio_es8311_report(s_mic, write, write_ctx);
    xiaotai_coprocessor_hosted_report(s_network, write, write_ctx);
    write(write_ctx, "parts declared in board.json, not driven yet: camera OV5647, 1 key");
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "waveshare-p4-rev3-v3", .revision = "rev3",
                 .profile_model = "ESP32-P4-WIFI6-Touch-LCD-3.5", .profile_chip = "ESP32-P4"},
    .init = init,
    .audio_input = audio_input,
    .audio_output = audio_output,
    .display = display,
    .network = network,
    .report = report,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }
