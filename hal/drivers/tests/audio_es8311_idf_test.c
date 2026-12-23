// SPDX-License-Identifier: MIT
/* Exercise the ESP-IDF playback vtable against a failing GPIO or board switch.
 * Track the lifetime of the shared I2S and codec handles independently of the
 * part itself, which normally lives until power-off. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "es7210_adc.h"
#include "es8311_codec.h"
#include "esp_codec_dev.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_bus_esp.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/port/mem.h"

enum { AMP_PIN = 10, ENABLE_MS = 120 };
static struct xiaotai_i2c_bus { int port; } bus;
static void *part;
static unsigned handles;
static struct {
    unsigned writes, delays, configs;
    bool level;
    esp_err_t gpio_error;
    xiaotai_err_t board_error;
} amp;

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    assert(kind == XIAOTAI_MEM_INTERNAL && !part);
    part = calloc(count, size);
    return part;
}

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *b) { return b ? b->port : -1; }
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *b) { (void)b; return 100000; }
void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *b) { return b; }

void *fake_handle_new(void);
void fake_handle_delete(const void *handle);

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *b, uint8_t address, uint32_t hz, void **out_dev)
{
    (void)b; (void)address; (void)hz;
    *out_dev = fake_handle_new();
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *b, void *dev)
{
    (void)b;
    fake_handle_delete(dev);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *b, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms)
{
    (void)b; (void)dev; (void)tx; (void)tx_size; (void)timeout_ms;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *b, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)b; (void)dev; (void)tx; (void)tx_size; (void)timeout_ms;
    memset(rx, 0, rx_size);
    return XIAOTAI_OK;
}

int fake_ctrl_delete(const audio_codec_ctrl_if_t *ctrl)
{
    if (!ctrl) return ESP_CODEC_DEV_INVALID_ARG;
    const int rc = ctrl->close ? ctrl->close(ctrl) : ESP_CODEC_DEV_OK;
    free((void *)ctrl);
    return rc;
}

void *fake_handle_new(void)
{
    void *handle = calloc(1, sizeof(audio_codec_if_t));
    assert(handle);
    ++handles;
    return handle;
}

void fake_handle_delete(const void *handle)
{
    assert(handle && handles);
    free((void *)handle);
    --handles;
}

static struct {
    unsigned calls;
    int masks[8];
    float gains[8];
    int fail_mask;
} adc_gain;

static int fake_codec_mute(const audio_codec_if_t *h, bool muted) { (void)h; (void)muted; return ESP_CODEC_DEV_OK; }
static int fake_codec_enable(const audio_codec_if_t *h, bool enabled) { (void)h; (void)enabled; return ESP_CODEC_DEV_OK; }
static int fake_codec_set_fs(const audio_codec_if_t *h, esp_codec_dev_sample_info_t *fs) { (void)h; (void)fs; return ESP_CODEC_DEV_OK; }
static int fake_codec_set_vol(const audio_codec_if_t *h, float db) { (void)h; (void)db; return ESP_CODEC_DEV_OK; }

static int fake_adc_set_gain(const audio_codec_if_t *h, int mask, float db)
{
    (void)h;
    assert(adc_gain.calls < 8u);
    adc_gain.masks[adc_gain.calls] = mask;
    adc_gain.gains[adc_gain.calls] = db;
    ++adc_gain.calls;
    if (adc_gain.fail_mask && (mask & adc_gain.fail_mask)) return ESP_CODEC_DEV_WRITE_FAIL;
    return ESP_CODEC_DEV_OK;
}

static audio_codec_if_t *fake_codec_alloc(void)
{
    audio_codec_if_t *c = fake_handle_new();
    c->mute = fake_codec_mute;
    c->enable = fake_codec_enable;
    c->set_fs = fake_codec_set_fs;
    c->set_mic_channel_gain = fake_adc_set_gain;
    c->set_vol = fake_codec_set_vol;
    return c;
}

const audio_codec_if_t *fake_es8311_new(es8311_codec_cfg_t *cfg)
{
    (void)cfg;
    return fake_codec_alloc();
}

const audio_codec_if_t *fake_es7210_new(es7210_codec_cfg_t *cfg)
{
    (void)cfg;
    return fake_codec_alloc();
}

esp_err_t i2s_new_channel(const i2s_chan_config_t *cfg, i2s_chan_handle_t *tx, i2s_chan_handle_t *rx)
{
    assert(cfg && (!!tx != !!rx));
    *(tx ? tx : rx) = fake_handle_new();
    return ESP_OK;
}

void i2s_del_channel(i2s_chan_handle_t channel) { fake_handle_delete(channel); }

esp_err_t gpio_config(const gpio_config_t *config)
{
    assert(config->pin_bit_mask == (1ULL << AMP_PIN) && config->mode == GPIO_MODE_OUTPUT);
    ++amp.configs;
    return ESP_OK;
}

esp_err_t gpio_set_level(int pin, uint32_t level)
{
    assert(pin == AMP_PIN && amp.configs == 1);
    ++amp.writes;
    amp.level = level;
    return amp.gpio_error;
}

static xiaotai_err_t board_amp(void *ctx, bool on)
{
    assert(ctx == &amp && !amp.configs);
    ++amp.writes;
    amp.level = on;
    return amp.board_error;
}

void vTaskDelay(unsigned ticks)
{
    assert(ticks == pdMS_TO_TICKS(ENABLE_MS));
    ++amp.delays;
}

static const xiaotai_audio_input_t *in;
static const xiaotai_audio_output_t *out;

static void create(int pin, bool active_low, bool use_board)
{
    memset(&amp, 0, sizeof(amp));
    const xiaotai_audio_es8311_config_t cfg = {
        .bus = &bus, .rate_hz = 16000, .group = 1, .amp_pin = pin, .amp_active_low = active_low,
        .amp = use_board ? board_amp : NULL, .amp_ctx = &amp, .amp_enable_ms = ENABLE_MS,
    };
    assert(xiaotai_audio_es8311_create(&cfg, &in, &out) == XIAOTAI_OK);
    assert(!handles && !amp.writes);
}

static void finish(void)
{
    assert(out->close(out->self) == XIAOTAI_OK);
    assert(!handles);
    free(part);
    part = NULL;
}

static void check_report(void *ctx, const char *line)
{
    assert(strstr(line, ctx));
}

static void check_error(xiaotai_err_t error)
{
    char expected[32];
    snprintf(expected, sizeof(expected), "last 0x%x)", (unsigned)error);
    xiaotai_audio_es8311_report(in, check_report, expected);
}

static void enable_retry(bool board, bool active_low, esp_err_t gpio_error, xiaotai_err_t expected)
{
    create(board ? -1 : AMP_PIN, active_low, board);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(amp.writes == 1 && amp.level == active_low);
    amp.gpio_error = gpio_error;
    amp.board_error = board ? expected : XIAOTAI_OK;
    assert(out->set_enabled(out->self, true) == expected);
    assert(amp.writes == 2 && amp.level != active_low && !amp.delays);
    check_error(expected);

    amp.gpio_error = ESP_OK;
    amp.board_error = XIAOTAI_OK;
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(amp.writes == 3 && amp.level != active_low && amp.delays == 1);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(amp.writes == 3 && amp.delays == 1);
    finish();
}

static void disable_retry(bool retry_on)
{
    create(-1, false, true);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    amp.board_error = XIAOTAI_ERR_TIMEOUT;
    assert(out->set_enabled(out->self, false) == XIAOTAI_ERR_TIMEOUT);
    assert(amp.writes == 3 && !amp.level && amp.delays == 1);

    amp.board_error = XIAOTAI_OK;
    assert(out->set_enabled(out->self, retry_on) == XIAOTAI_OK);
    assert(amp.writes == 4 && amp.level == retry_on);
    assert(out->set_enabled(out->self, retry_on) == XIAOTAI_OK);
    assert(amp.writes == 4 && amp.delays == (retry_on ? 2u : 1u));
    finish();
}

static void failed_open_and_close(bool board)
{
    create(board ? -1 : AMP_PIN, false, board);
    amp.board_error = XIAOTAI_ERR_NOT_FOUND;
    amp.gpio_error = ESP_ERR_TIMEOUT;
    const xiaotai_err_t expected = board ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_ERR_TIMEOUT;
    assert(out->open(out->self) == expected);
    assert(amp.writes == 1 && !amp.level && !handles);
    assert(out->set_enabled(out->self, true) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_audio_es8311_report(in, check_report, "stopped (opens 0,");
    check_error(expected);

    for (unsigned i = 0; i < 100; ++i) {
        unsigned before = amp.writes;
        amp.board_error = XIAOTAI_OK;
        amp.gpio_error = ESP_OK;
        assert(out->open(out->self) == XIAOTAI_OK);
        assert(amp.writes == before + 1 && !amp.level && handles);
        assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
        amp.board_error = XIAOTAI_ERR_NOT_FOUND;
        amp.gpio_error = ESP_ERR_TIMEOUT;
        assert(out->close(out->self) == expected);
        assert(amp.writes == before + 3 && !amp.level && !handles);
        assert(out->set_enabled(out->self, true) == XIAOTAI_ERR_INVALID_STATE);
        check_error(expected);
    }
    amp.board_error = XIAOTAI_OK;
    amp.gpio_error = ESP_OK;
    assert(out->open(out->self) == XIAOTAI_OK);
    finish();
}

/* Capture keeps the shared device running. Reopening playback must confirm
 * the amplifier is off without restarting capture. */
static void close_while_capturing(bool board)
{
    create(board ? -1 : AMP_PIN, false, board);
    assert(in->open(in->self) == XIAOTAI_OK);
    const unsigned active_handles = handles;
    assert(active_handles && amp.writes == 1 && !amp.level);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(amp.writes == 1);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(amp.writes == 2 && amp.level && amp.delays == 1);

    amp.board_error = XIAOTAI_ERR_TIMEOUT;
    amp.gpio_error = ESP_ERR_TIMEOUT;
    assert(out->close(out->self) == XIAOTAI_ERR_TIMEOUT);
    assert(handles == active_handles && amp.writes == 3 && !amp.level);

    amp.board_error = XIAOTAI_ERR_NOT_FOUND;
    amp.gpio_error = ESP_FAIL;
    const xiaotai_err_t expected = board ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_FAIL;
    assert(out->open(out->self) == expected);
    check_error(expected);
    assert(out->set_enabled(out->self, true) == XIAOTAI_ERR_INVALID_STATE);
    assert(amp.writes == 4 && !amp.level && amp.delays == 1);
    assert(handles == active_handles);
    xiaotai_audio_es8311_report(in, check_report, "running (opens 1,");
    /* The I2S stub has no samples. A closed input would reject the read. */
    int16_t frame[2];
    size_t size;
    assert(in->read(in->self, frame, sizeof(frame), &size) == XIAOTAI_ERR_TIMEOUT);
    assert(size == 0);

    amp.board_error = XIAOTAI_OK;
    amp.gpio_error = ESP_OK;
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(amp.writes == 5 && !amp.level && amp.delays == 1);
    assert(out->set_enabled(out->self, false) == XIAOTAI_OK);
    assert(amp.writes == 5);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(amp.writes == 6 && amp.level && amp.delays == 2);
    xiaotai_audio_es8311_report(in, check_report, "running (opens 1,");
    assert(in->close(in->self) == XIAOTAI_OK);
    finish();
}

static void es7210_reference_gain(void)
{
    memset(&amp, 0, sizeof(amp));
    memset(&adc_gain, 0, sizeof(adc_gain));
    const xiaotai_audio_es8311_config_t cfg = {
        .bus = &bus, .adc_address = 0x41, .rate_hz = 16000, .group = 1,
        .amp_pin = -1, .mic_gain_db = 24,
    };
    assert(xiaotai_audio_es8311_create(&cfg, &in, &out) == XIAOTAI_OK);
    assert(in->desc.channels == 4);
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(adc_gain.calls == 2u);
    assert(adc_gain.masks[0] == (ES7210_SEL_MIC1 | ES7210_SEL_MIC2) && adc_gain.gains[0] == 24.0f);
    assert(adc_gain.masks[1] == ES7210_SEL_MIC3 && adc_gain.gains[1] == 0.0f);

    /* Updating mic gain adjusts MIC1|MIC2 only, keeping MIC3 reference at 0 dB. */
    assert(in->set_gain_db(in->self, 18) == XIAOTAI_OK);
    assert(adc_gain.calls == 3u);
    assert(adc_gain.masks[2] == (ES7210_SEL_MIC1 | ES7210_SEL_MIC2) && adc_gain.gains[2] == 18.0f);
    assert(in->close(in->self) == XIAOTAI_OK);
    assert(!handles);

    /* Failure while zeroing MIC3 reference gain fails open and rolls back cleanly. */
    memset(&adc_gain, 0, sizeof(adc_gain));
    adc_gain.fail_mask = ES7210_SEL_MIC3;
    assert(in->open(in->self) == XIAOTAI_FAIL);
    assert(!handles);
    free(part);
    part = NULL;
}

int main(void)
{
    enable_retry(false, false, ESP_FAIL, XIAOTAI_FAIL);
    enable_retry(false, true, ESP_ERR_TIMEOUT, XIAOTAI_ERR_TIMEOUT);
    enable_retry(true, false, ESP_OK, XIAOTAI_ERR_NOT_FOUND);
    enable_retry(true, false, ESP_OK, XIAOTAI_ERR_TIMEOUT);
    disable_retry(false);
    disable_retry(true);
    failed_open_and_close(true);
    failed_open_and_close(false);
    close_while_capturing(true);
    close_while_capturing(false);
    es7210_reference_gain();

    create(-1, false, false);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(!amp.writes && !amp.delays);
    finish();
    return 0;
}
