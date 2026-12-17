// SPDX-License-Identifier: MIT
/* ESP-Mosaico (ESP32-S31) as a 3.0 board table (xiaotai/board_ops.h): the
 * CO5300 AMOLED on quad SPI with CST9217/CST9220 touch, the ES8311 codec
 * (I2S0, speaker amplifier on GPIO45, second capture channel the codec's
 * loopback for the echo canceller), the AI key (GPIO7, active low) and the
 * chip's own Wi-Fi, driven by the network engine (net/), with the network the
 * board's own system (Vibe Mode) keeps as the fallback. Facts: board.json;
 * pins, the glass maker's panel sequence and the two core board revisions as
 * on the 2.x board.
 *
 * Core board V1.0 has one I2C bus on GPIO0/GPIO1 for everything on the board
 * and the modules. V1.2 moved the board's own chips to GPIO56/GPIO3, left
 * GPIO0/GPIO1 to the modules and swapped the panel's clock and reset pins.
 * The IMU (0x69) and the fuel gauge (0x55) of V1.0 answer on GPIO0/GPIO1
 * without any supply switched on, so a probe there tells the two apart. */
#include <stdbool.h>
#include <stdio.h>

#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/display_co5300.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/network_wifi.h"
#include "xiaotai/drivers/power_gpio.h"

#define PANEL_SIZE 480U
#define IMU_ADDRESS 0x69
#define FUEL_GAUGE_ADDRESS 0x55

static xiaotai_i2c_bus_t *s_module_bus, *s_board_bus;
static bool s_v10;
static const xiaotai_display_t *s_display;
static const xiaotai_audio_input_t *s_mic;
static const xiaotai_audio_output_t *s_speaker;
static const xiaotai_network_t *s_network;
static const xiaotai_input_t *s_key;

/* VCC_3V3 (GPIO60, low on) feeds the screen and the module headers. The
 * vendor ramps it over 50 ms so the inrush does not pull the chip's supply
 * down; it stays on for the boot. */
static const xiaotai_power_gpio_config_t s_rail = {
    .pin = 60, .active_low = true, .ramp_ms = 50, .ramp_hz = 100000, .ramp_timer = 1, .ramp_channel = 1,
};
/* V1.0 only: the codec's 3.3 V regulator, high on. */
static const xiaotai_power_gpio_config_t s_codec_power_v10 = {.pin = 56};

/* The glass maker's CO5300 sequence: sleep out, its page-20 settings, RGB565,
 * brightness control on at full, the whole 480 x 480 frame. The driver turns
 * the display on once the frame is black. */
static const uint8_t s_page20[] = {0x20}, s_reg19[] = {0x10}, s_reg1c[] = {0xa0}, s_page0[] = {0x00};
static const uint8_t s_spi_mode[] = {0x80}, s_rgb565[] = {0x55}, s_brightness_control[] = {0x20};
static const uint8_t s_brightness[] = {0xff}, s_high_brightness[] = {0xff}, s_frame[] = {0x00, 0x00, 0x01, 0xdf};
static const xiaotai_display_co5300_command_t s_panel_init[] = {
    {0x11, NULL, 0, 600},           {0xfe, s_page20, 1, 0},          {0x19, s_reg19, 1, 0},
    {0x1c, s_reg1c, 1, 0},          {0xfe, s_page0, 1, 0},           {0xc4, s_spi_mode, 1, 0},
    {0x3a, s_rgb565, 1, 0},         {0x53, s_brightness_control, 1, 0}, {0x51, s_brightness, 1, 0},
    {0x63, s_high_brightness, 1, 0}, {0x2a, s_frame, 4, 0},          {0x2b, s_frame, 4, 0},
};

static xiaotai_err_t init(void *ctx)
{
    (void)ctx;
    const xiaotai_i2c_bus_config_t module_bus = {.port = 0, .sda_pin = 0, .scl_pin = 1, .hz = 400000, .pullup = true};
    xiaotai_err_t err = xiaotai_i2c_bus_open(&module_bus, &s_module_bus);
    if (err != XIAOTAI_OK) return err;
    s_v10 = xiaotai_i2c_bus_probe(s_module_bus, IMU_ADDRESS) == XIAOTAI_OK ||
            xiaotai_i2c_bus_probe(s_module_bus, FUEL_GAUGE_ADDRESS) == XIAOTAI_OK;
    if (s_v10) {
        s_board_bus = s_module_bus;
        err = xiaotai_power_gpio_on(&s_codec_power_v10);
    } else {
        const xiaotai_i2c_bus_config_t board_bus = {.port = 1, .sda_pin = 56, .scl_pin = 3, .hz = 400000,
                                                    .pullup = true};
        err = xiaotai_i2c_bus_open(&board_bus, &s_board_bus);
    }
    if (err == XIAOTAI_OK) err = xiaotai_power_gpio_on(&s_rail);
    if (err != XIAOTAI_OK) return err;
    const xiaotai_button_gpio_config_t key = {.pin = 7, .active_low = true, .pullup = true, .role = "main",
                                              .debounce_ms = 30};
    err = xiaotai_button_gpio_create(&key, &s_key);
    if (err != XIAOTAI_OK) return err;
    const xiaotai_audio_es8311_config_t audio = {
        .bus = s_board_bus, .address = 0x19, .i2c_hz = 400000,
        .i2s_port = 0, .mclk_pin = 54, .bclk_pin = 37, .ws_pin = 49, .din_pin = 40, .dout_pin = 52,
        .rate_hz = 16000, .mclk_multiple = 256, .dma_descriptors = 6, .dma_frames = 240,
        .amp_pin = 45, .amp_enable_ms = 120, .mic_gain_db = 30, .group = 1,
    };
    err = xiaotai_audio_es8311_create(&audio, &s_mic, &s_speaker);
    if (err != XIAOTAI_OK) return err;
    const xiaotai_display_co5300_config_t display = {
        .spi_host = 1, /* SPI2 */
        .sclk_pin = s_v10 ? 44 : 42, .cs_pin = 50, .data_pins = {36, 51, 35, 9}, .reset_pin = s_v10 ? 42 : 44,
        .hz = 40000000, .width = PANEL_SIZE, .height = PANEL_SIZE, .transfer_pixels = PANEL_SIZE * 24,
        .init = s_panel_init, .init_count = sizeof(s_panel_init) / sizeof(s_panel_init[0]),
        /* CST9217 (V1.0) or CST9220 (V1.2); reset not wired, interrupt (GPIO6) not used. */
        .touch_bus = s_board_bus, .touch_address = 0x5a, .touch_hz = 400000,
    };
    err = xiaotai_display_co5300_create(&display, &s_display);
    if (err != XIAOTAI_OK) return err;
    /* Vibe Mode keeps the network chosen there in its own store. */
    const xiaotai_network_wifi_config_t network = {
        .provisioning = XIAOTAI_PROVISION_PORTAL | XIAOTAI_PROVISION_SERIAL,
        .store = "sysmeta", .space = "shared", .ssid_key = "wifi_ssid", .password_key = "wifi_password",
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

static void scan(xiaotai_i2c_bus_t *bus, const char *name, xiaotai_hal_write_fn_t write, void *write_ctx)
{
    char line[160];
    int at = snprintf(line, sizeof(line), "%s answers at:", name);
    for (unsigned address = 0x08; address < 0x78 && at > 0 && (size_t)at < sizeof(line) - 6; ++address)
        if (xiaotai_i2c_bus_probe(bus, (uint8_t)address) == XIAOTAI_OK)
            at += snprintf(line + at, sizeof(line) - (size_t)at, " 0x%02x", address);
    write(write_ctx, line);
}

static void report(void *ctx, xiaotai_hal_write_fn_t write, void *write_ctx)
{
    (void)ctx;
    write(write_ctx, s_v10 ? "board espressif-esp-mosaico-v3, core board 1.0 (ESP32-S31, 16 MB flash, 16 MB PSRAM)"
                           : "board espressif-esp-mosaico-v3, core board 1.2 (ESP32-S31, 16 MB flash, 16 MB PSRAM)");
    scan(s_module_bus, "i2c0 (sda 0, scl 1, 400 kHz)", write, write_ctx);
    if (!s_v10) scan(s_board_bus, "i2c1 (sda 56, scl 3, 400 kHz)", write, write_ctx);
    xiaotai_display_co5300_report(s_display, write, write_ctx);
    xiaotai_audio_es8311_report(s_mic, write, write_ctx);
    xiaotai_network_wifi_report(s_network, write, write_ctx);
    xiaotai_button_gpio_report(s_key, write, write_ctx);
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "espressif-esp-mosaico-v3", .revision = "1.2",
                 .profile_model = "ESP-MOSAICO", .profile_chip = "ESP32-S31"},
    .init = init,
    .audio_input = audio_input,
    .audio_output = audio_output,
    .display = display,
    .network = network,
    .input = input,
    .report = report,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }
