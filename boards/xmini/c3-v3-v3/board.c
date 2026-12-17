// SPDX-License-Identifier: MIT
/* Xmini-C3 V3 board as a 3.0 board table (xiaotai/board_ops.h), the first T1
 * board: ESP32-C3 without PSRAM, a 128 x 64 SSD1306 OLED and the ES8311 codec
 * on one I2C bus (I2C0, SDA 0, SCL 1, 400 kHz, internal pull-ups), the codec
 * on I2S0, the speaker amplifier on GPIO10 (high on), the BOOT key (GPIO9,
 * active low) and the chip's own Wi-Fi, driven by the network engine (net/).
 * Facts: board.json; pins as on the 2.x board's V3 wiring. No camera, no
 * touch.
 *
 * The codec answers at 0x18 or 0x19 and the OLED at 0x3c or 0x3d depending on
 * the module; the board takes whichever answers, the first one first. The
 * original (pre-V3) wiring, with the amplifier on the flash supply pin, is
 * not supported by this table. */
#include <stdio.h>

#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/display_ssd1306.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/network_wifi.h"

static xiaotai_i2c_bus_t *s_i2c;
static const xiaotai_display_t *s_display;
static const xiaotai_network_t *s_network;
static const xiaotai_input_t *s_key;
static const xiaotai_audio_input_t *s_mic;
static const xiaotai_audio_output_t *s_speaker;
static uint8_t s_codec_address, s_oled_address;

/* The first of two addresses that acknowledges; 0 when neither does. */
static uint8_t answering(uint8_t first, uint8_t second)
{
    if (xiaotai_i2c_bus_probe(s_i2c, first) == XIAOTAI_OK) return first;
    if (xiaotai_i2c_bus_probe(s_i2c, second) == XIAOTAI_OK) return second;
    return 0;
}

static xiaotai_err_t init(void *ctx)
{
    (void)ctx;
    const xiaotai_i2c_bus_config_t i2c = {.port = 0, .sda_pin = 0, .scl_pin = 1, .hz = 400000, .pullup = true};
    xiaotai_err_t err = xiaotai_i2c_bus_open(&i2c, &s_i2c);
    if (err != XIAOTAI_OK) return err;
    s_codec_address = answering(0x18, 0x19);
    s_oled_address = answering(0x3c, 0x3d);
    if (!s_codec_address || !s_oled_address) return XIAOTAI_ERR_NOT_FOUND;
    /* The BOOT contact can drop out for 30 ms and more under one press: a
     * level must hold 80 ms, so that is never a second click. */
    const xiaotai_button_gpio_config_t key = {.pin = 9, .active_low = true, .pullup = true, .role = "main",
                                              .debounce_ms = 80};
    err = xiaotai_button_gpio_create(&key, &s_key);
    if (err != XIAOTAI_OK) return err;
    /* Mounted turned: both mirrors, as on the 2.x board. */
    const xiaotai_display_ssd1306_config_t oled = {
        .bus = s_i2c, .address = s_oled_address, .width = 128, .height = 64, .mirror_x = true, .mirror_y = true,
    };
    err = xiaotai_display_ssd1306_create(&oled, &s_display);
    if (err != XIAOTAI_OK) return err;
    /* One microphone and the codec's loopback, 16 kHz like the other 3.0
     * boards; 24 dB on the microphone as on the 2.x board. */
    const xiaotai_audio_es8311_config_t audio = {
        .bus = s_i2c, .address = s_codec_address,
        .i2s_port = 0, .mclk_pin = 8, .bclk_pin = 7, .ws_pin = 5, .din_pin = 6, .dout_pin = 4,
        .rate_hz = 16000, .mclk_multiple = 256, .dma_descriptors = 4, .dma_frames = 240,
        .amp_pin = 10, .amp_enable_ms = 120, .mic_gain_db = 24, .group = 1,
    };
    err = xiaotai_audio_es8311_create(&audio, &s_mic, &s_speaker);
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
    write(write_ctx, "board xmini-c3-v3-v3 (ESP32-C3, 16 MB flash, no PSRAM, T1)");
    char line[160];
    int at = snprintf(line, sizeof(line), "i2c0 (sda 0, scl 1, 400 kHz) answers at:");
    for (unsigned address = 0x08; address < 0x78 && at > 0 && (size_t)at < sizeof(line) - 6; ++address)
        if (xiaotai_i2c_bus_probe(s_i2c, (uint8_t)address) == XIAOTAI_OK)
            at += snprintf(line + at, sizeof(line) - (size_t)at, " 0x%02x", address);
    write(write_ctx, line);
    xiaotai_display_ssd1306_report(s_display, write, write_ctx);
    xiaotai_audio_es8311_report(s_mic, write, write_ctx);
    xiaotai_network_wifi_report(s_network, write, write_ctx);
    xiaotai_button_gpio_report(s_key, write, write_ctx);
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "xmini-c3-v3-v3", .revision = "V3", .profile_model = "Xmini-C3-V3",
                 .profile_chip = "ESP32-C3"},
    .init = init,
    .audio_input = audio_input,
    .audio_output = audio_output,
    .display = display,
    .network = network,
    .input = input,
    .report = report,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }
