// SPDX-License-Identifier: MIT
/* LCKFB ESP32-S3 board (立创·实战派) as a 3.0 board table
 * (xiaotai/board_ops.h): the 320 x 240 ST7789 LCD on SPI3 with its FT5x06
 * touch on I2C0, the ES7210 microphones and the ES8311 speaker on I2S0, the
 * GC2145/GC0308 camera on the DVP port, the BOOT key (GPIO0, active low) and
 * the chip's own Wi-Fi, driven by the network engine (net/). Facts:
 * board.json; pins as on the 2.x board.
 *
 * The panel's chip select, the speaker amplifier and the camera supply sit on
 * a PCA9557 I/O expander (I2C0, 0x19): IO0 panel CS (low selects), IO1
 * amplifier (high on), IO2 camera supply (low on). Panel CS stays high
 * (deselected) during boot and SPI3 Mode 2 setup/reset, then is pulled low by
 * xiaotai_board_spi_lcd_select() right before esp_lcd_panel_init() (matching
 * the verified 2.x sequence); the audio and camera parts switch their lines
 * through expander_line() while keeping s_levels synchronized. */
#include <stdbool.h>
#include <stdio.h>

#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/drivers/camera_dvp.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/display_st7789.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/network_wifi.h"
#include "xiaotai/port/os.h"

#define EXPANDER_ADDRESS 0x19
#define EXPANDER_OUTPUT 0x01
#define EXPANDER_CONFIG 0x03
#define LINE_LCD_CS 0x01U
#define LINE_AMP 0x02U
#define LINE_CAMERA_OFF 0x04U
/* Outputs: IO0 high (panel deselected until SPI3 Mode 2 clock polarity settles),
 * IO1 low (amplifier off), IO2 high (camera off).
 * Directions: IO0..IO2 outputs, the rest inputs as at reset. */
#define EXPANDER_LEVELS (LINE_LCD_CS | LINE_CAMERA_OFF)
#define EXPANDER_DIRECTIONS 0xf8

static xiaotai_i2c_bus_t *s_i2c;
static const xiaotai_display_t *s_display;
static const xiaotai_network_t *s_network;
static const xiaotai_input_t *s_key;
static const xiaotai_audio_input_t *s_mic;
static const xiaotai_audio_output_t *s_speaker;
static const xiaotai_camera_t *s_camera;
/* What the expander's output register holds. Display CS, amplifier (audio
 * task) and camera supply (camera worker) share this byte under a mutex. */
static xiaotai_mutex_t s_expander_lock;
static bool s_expander_lock_ready;
static uint8_t s_levels = EXPANDER_LEVELS;

static xiaotai_err_t expander(void)
{
    if (!s_expander_lock_ready) {
        const xiaotai_err_t lock_err = xiaotai_mutex_init(&s_expander_lock);
        if (lock_err != XIAOTAI_OK) return lock_err;
        s_expander_lock_ready = true;
    }
    /* Levels before directions, so no pin glitches when it turns to output. */
    if (!xiaotai_mutex_lock(&s_expander_lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_TIMEOUT;
    const uint8_t levels[] = {EXPANDER_OUTPUT, EXPANDER_LEVELS};
    const uint8_t directions[] = {EXPANDER_CONFIG, EXPANDER_DIRECTIONS};
    xiaotai_err_t err = xiaotai_i2c_bus_write(s_i2c, EXPANDER_ADDRESS, levels, sizeof(levels));
    if (err == XIAOTAI_OK) err = xiaotai_i2c_bus_write(s_i2c, EXPANDER_ADDRESS, directions, sizeof(directions));
    if (err == XIAOTAI_OK) s_levels = EXPANDER_LEVELS;
    xiaotai_mutex_unlock(&s_expander_lock);
    return err;
}

static xiaotai_err_t expander_line(uint8_t line, bool high)
{
    if (!s_i2c || !s_expander_lock_ready) return XIAOTAI_ERR_INVALID_STATE;
    if (!xiaotai_mutex_lock(&s_expander_lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_TIMEOUT;
    const uint8_t levels = high ? (uint8_t)(s_levels | line) : (uint8_t)(s_levels & ~line);
    const uint8_t write[] = {EXPANDER_OUTPUT, levels};
    const xiaotai_err_t err = xiaotai_i2c_bus_write(s_i2c, EXPANDER_ADDRESS, write, sizeof(write));
    if (err == XIAOTAI_OK) s_levels = levels;
    xiaotai_mutex_unlock(&s_expander_lock);
    return err;
}

xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected);
xiaotai_err_t xiaotai_board_spi_lcd_select(bool selected)
{
    return expander_line(LINE_LCD_CS, !selected);
}

static xiaotai_err_t amplifier(void *ctx, bool on)
{
    (void)ctx;
    return expander_line(LINE_AMP, on);
}

static xiaotai_err_t camera_supply(void *ctx, bool on)
{
    (void)ctx;
    return expander_line(LINE_CAMERA_OFF, !on);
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
        /* GPIO42 drives the SI2301C active-low high-side MOSFET gate: fixed GPIO
         * level (backlight_hz = 0) matches the verified 2.x board drive and avoids
         * LEDC timer/clock contention with the DVP camera XCLK. */
        .backlight_pin = 42, .backlight_active_low = true, .backlight_hz = 0,
        /* The controller reports the native frame turned: mirror x, then swap. */
        .touch_bus = s_i2c, .touch_reset_pin = -1,
        .touch_mirror_x = true, .touch_swap_xy = true,
    };
    err = xiaotai_display_st7789_create(&display, &s_display);
    if (err != XIAOTAI_OK) return err;
    /* ES7210 captures (MIC1/MIC2 microphones, MIC3 the speaker loopback), the
     * ES8311 plays; fixed 24 dB on the microphones as on the 2.x board. */
    const xiaotai_audio_es8311_config_t audio = {
        .bus = s_i2c, .adc_address = 0x41,
        .i2s_port = 0, .mclk_pin = 38, .bclk_pin = 14, .ws_pin = 13, .din_pin = 12, .dout_pin = 45,
        .rate_hz = 16000, .mclk_multiple = 256, .dma_descriptors = 6, .dma_frames = 240,
        .amp_pin = -1, .amp = amplifier, .amp_enable_ms = 120, .mic_gain_db = 24, .group = 1,
    };
    err = xiaotai_audio_es8311_create(&audio, &s_mic, &s_speaker);
    if (err != XIAOTAI_OK) return err;
    /* GC2145 or GC0308, QVGA YUV422; the clock on PWM timer 1 channel 1. The
     * picture stands upright after three quarter turns clockwise. */
    const xiaotai_camera_dvp_config_t dvp = {
        .sccb = s_i2c, .xclk_pin = 5, .xclk_hz = 20000000, .xclk_timer = 1, .xclk_channel = 1,
        .data_pins = {16, 18, 8, 17, 15, 6, 4, 9}, .vsync_pin = 3, .href_pin = 46, .pclk_pin = 7,
        .sensor_id = 0x2145, .alternate_sensor_id = 0x009b, .width = 320, .height = 240, .rotation = 3,
        .buffers = 2, .power = camera_supply, .power_settle_ms = 10,
    };
    err = xiaotai_camera_dvp_create(&dvp, &s_camera);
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

static const xiaotai_camera_t *camera(void *ctx, size_t index)
{
    (void)ctx;
    return index == 0 ? s_camera : NULL;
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
    xiaotai_audio_es8311_report(s_mic, write, write_ctx);
    xiaotai_camera_dvp_report(s_camera, write, write_ctx);
    xiaotai_network_wifi_report(s_network, write, write_ctx);
    xiaotai_button_gpio_report(s_key, write, write_ctx);
}

static const xiaotai_board_ops_t s_board = {
    .identity = {.model = "lckfb-szpi-esp32s3-v3", .revision = "1.0.1",
                 .profile_model = "LCKFB-SZPI-ESP32S3-V1.0.1", .profile_chip = "ESP32-S3"},
    .init = init,
    .audio_input = audio_input,
    .audio_output = audio_output,
    .display = display,
    .camera = camera,
    .network = network,
    .input = input,
    .report = report,
};

const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }
