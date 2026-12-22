// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/audio_es8311.h. The codec is configured through
 * Espressif's esp_codec_dev (ES8311 driver, I2C control on the shared bus);
 * the samples go straight through the I2S channels with bounded waits. The
 * channels report DMA queue overflows (capture not read in time, playback not
 * fed in time) as overruns. With an ES7210 that captures, both chips are
 * driven through their codec interfaces directly (no esp_codec_dev device):
 * its data interface would set the playback slots back to 16 bits and the two
 * directions would no longer share the bit clock. */
#include "xiaotai/drivers/audio_es8311.h"

#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "es7210_adc.h"
#include "es8311_codec.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "xiaotai/port/mem.h"

#define READ_TIMEOUT_MS 100
#define GAIN_MAX_DB 30
#define ADC_SLOTS 4U
/* ES7210 inputs that are microphones (MIC3 is the speaker loopback). */
#define ADC_MICS (ES7210_SEL_MIC1 | ES7210_SEL_MIC2)

typedef struct {
    xiaotai_audio_input_t input;
    xiaotai_audio_output_t output;
    xiaotai_audio_es8311_config_t config;
    i2s_chan_handle_t tx, rx;
    const audio_codec_ctrl_if_t *ctrl, *adc_ctrl;
    const audio_codec_gpio_if_t *gpio;
    const audio_codec_if_t *codec, *adc;
    const audio_codec_data_if_t *data;
    esp_codec_dev_handle_t device;
    bool input_open, output_open, running;
    bool amp_known, amp_on;
    bool amp_configured; /* the amplifier pin is set up once: configuring it again makes IDF warn */
    xiaotai_err_t last_error;
    volatile uint32_t rx_overruns, tx_underruns;
    uint32_t rx_errors, tx_errors, opens;
} es8311_t;

static xiaotai_err_t from_esp(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    default: return XIAOTAI_FAIL;
    }
}

static IRAM_ATTR bool on_rx_overflow(i2s_chan_handle_t handle, i2s_event_data_t *event, void *ctx)
{
    (void)handle; (void)event;
    ++((es8311_t *)ctx)->rx_overruns;
    return false;
}

static IRAM_ATTR bool on_tx_overflow(i2s_chan_handle_t handle, i2s_event_data_t *event, void *ctx)
{
    (void)handle; (void)event;
    ++((es8311_t *)ctx)->tx_underruns;
    return false;
}

static xiaotai_err_t set_amp(es8311_t *a, bool on)
{
    xiaotai_err_t err = XIAOTAI_OK;
    if (a->config.amp_pin >= 0)
        err = from_esp(gpio_set_level(a->config.amp_pin, on != a->config.amp_active_low));
    else if (a->config.amp)
        err = a->config.amp(a->config.amp_ctx, on);

    /* A failed write leaves even the previously confirmed level uncertain. */
    a->amp_known = err == XIAOTAI_OK;
    if (err != XIAOTAI_OK) {
        a->last_error = err;
        return err;
    }
    a->amp_on = on;
    return XIAOTAI_OK;
}

static uint8_t capture_slots(const es8311_t *a) { return a->config.adc_address ? ADC_SLOTS : 2U; }

static xiaotai_err_t from_codec(int err) { return err == ESP_CODEC_DEV_OK ? XIAOTAI_OK : XIAOTAI_FAIL; }

/* The ES7210's TDM capture: 4 slots of 16 bits, a 32-bit word select. */
static esp_err_t init_tdm_rx(i2s_chan_handle_t rx, const xiaotai_audio_es8311_config_t *c)
{
#if SOC_I2S_SUPPORTS_TDM
    i2s_tdm_config_t tdm = {
        .clk_cfg = I2S_TDM_CLK_DEFAULT_CONFIG(c->rate_hz),
        .slot_cfg = I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO,
                                                        I2S_TDM_SLOT0 | I2S_TDM_SLOT1 | I2S_TDM_SLOT2 | I2S_TDM_SLOT3),
        .gpio_cfg = {.mclk = I2S_GPIO_UNUSED, .bclk = c->bclk_pin, .ws = c->ws_pin, .dout = I2S_GPIO_UNUSED,
                     .din = c->din_pin},
    };
    tdm.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_16BIT;
    tdm.slot_cfg.total_slot = ADC_SLOTS;
    tdm.slot_cfg.ws_width = ADC_SLOTS * 8U;
    tdm.slot_cfg.left_align = true;
    tdm.clk_cfg.mclk_multiple = (i2s_mclk_multiple_t)c->mclk_multiple;
    return i2s_channel_init_tdm_mode(rx, &tdm);
#else
    (void)rx;
    (void)c;
    return ESP_ERR_NOT_SUPPORTED;
#endif
}

/* Both chips through their codec interfaces: the ES8311 plays, the ES7210
 * captures all four inputs. */
static xiaotai_err_t start_codecs_direct(es8311_t *a)
{
    const xiaotai_audio_es8311_config_t *c = &a->config;
    audio_codec_i2c_cfg_t i2c = {
        .port = 0, .addr = (uint8_t)(c->adc_address << 1), .bus_handle = xiaotai_i2c_bus_native(c->bus),
        .clock_speed_hz = (int)(c->i2c_hz ? c->i2c_hz : xiaotai_i2c_bus_hz(c->bus)),
    };
    a->adc_ctrl = audio_codec_new_i2c_ctrl(&i2c);
    if (!a->adc_ctrl) return XIAOTAI_ERR_NO_MEM;
    es7210_codec_cfg_t adc = {
        .ctrl_if = a->adc_ctrl, .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4,
        .mclk_src = ES7210_MCLK_FROM_PAD, .mclk_div = c->mclk_multiple,
    };
    a->adc = es7210_codec_new(&adc);
    if (!a->adc) return XIAOTAI_FAIL;
    esp_codec_dev_sample_info_t out = {.bits_per_sample = 16, .channel = 2, .sample_rate = c->rate_hz,
                                       .mclk_multiple = c->mclk_multiple};
    esp_codec_dev_sample_info_t in = out;
    in.channel = ADC_SLOTS;
    xiaotai_err_t err = from_codec(a->codec->mute(a->codec, true));
    if (err == XIAOTAI_OK) err = from_codec(a->codec->set_fs(a->codec, &out));
    if (err == XIAOTAI_OK) err = from_codec(a->codec->enable(a->codec, true));
    if (err == XIAOTAI_OK) err = from_codec(a->codec->mute(a->codec, false));
    if (err == XIAOTAI_OK) err = from_codec(a->adc->set_fs(a->adc, &in));
    if (err == XIAOTAI_OK) err = from_codec(a->adc->enable(a->adc, true));
    if (err == XIAOTAI_OK) err = from_codec(a->adc->set_mic_channel_gain(a->adc, ADC_MICS, (float)c->mic_gain_db));
    return err;
}

static void teardown(es8311_t *a)
{
    if (a->device) esp_codec_dev_delete(a->device);
    if (a->adc) audio_codec_delete_codec_if(a->adc);
    if (a->adc_ctrl) audio_codec_delete_ctrl_if(a->adc_ctrl);
    if (a->codec) audio_codec_delete_codec_if(a->codec);
    if (a->data) audio_codec_delete_data_if(a->data);
    if (a->ctrl) audio_codec_delete_ctrl_if(a->ctrl);
    if (a->gpio) audio_codec_delete_gpio_if(a->gpio);
    if (a->tx) i2s_del_channel(a->tx);
    if (a->rx) i2s_del_channel(a->rx);
    a->device = NULL;
    a->adc = NULL;
    a->adc_ctrl = NULL;
    a->codec = NULL;
    a->data = NULL;
    a->ctrl = NULL;
    a->gpio = NULL;
    a->tx = a->rx = NULL;
    a->running = false;
}

/* Starts the codec and both directions; the amplifier stays off. */
static xiaotai_err_t start(es8311_t *a)
{
    if (a->running) return XIAOTAI_OK;
    const xiaotai_audio_es8311_config_t *c = &a->config;
    if (c->amp_pin >= 0) {
        const gpio_config_t pin = {.pin_bit_mask = 1ull << c->amp_pin, .mode = GPIO_MODE_OUTPUT};
        if (!a->amp_configured && gpio_config(&pin) != ESP_OK) return XIAOTAI_FAIL;
        a->amp_configured = true;
    }
    /* Confirm silence before allocating any I2S or codec handles. */
    const xiaotai_err_t amp_err = set_amp(a, false);
    if (amp_err != XIAOTAI_OK) return amp_err;
    /* Playback drives the clocks (master); capture shares them as the slave of
     * the same controller, which the driver joins into full duplex. Adding the
     * second channel to a controller this driver already holds makes IDF 6.1
     * warn that the controller is occupied (by the I2S driver itself), so that
     * notice is held back for this one call. A controller held by another
     * component still fails here with an error from i2s_common. */
    i2s_chan_config_t chan = I2S_CHANNEL_DEFAULT_CONFIG(c->i2s_port, I2S_ROLE_MASTER);
    chan.dma_desc_num = c->dma_descriptors;
    chan.dma_frame_num = c->dma_frames;
    chan.auto_clear = true;
    esp_err_t err = i2s_new_channel(&chan, &a->tx, NULL);
    chan.role = I2S_ROLE_SLAVE;
    if (err == ESP_OK) {
        const esp_log_level_t level = esp_log_level_get("i2s_platform");
        esp_log_level_set("i2s_platform", ESP_LOG_ERROR);
        err = i2s_new_channel(&chan, NULL, &a->rx);
        esp_log_level_set("i2s_platform", level);
    }
    i2s_std_config_t std = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(c->rate_hz),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO),
        .gpio_cfg = {.mclk = c->mclk_pin, .bclk = c->bclk_pin, .ws = c->ws_pin, .dout = c->dout_pin,
                     .din = c->din_pin},
    };
    std.clk_cfg.mclk_multiple = (i2s_mclk_multiple_t)c->mclk_multiple;
    if (c->adc_address) {
        /* 2 x 32 bits on the wire, as long as the ES7210's 4 x 16-bit frame. */
        std.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
        std.slot_cfg.ws_width = 32;
        std.gpio_cfg.din = I2S_GPIO_UNUSED;
    }
    if (err == ESP_OK) err = i2s_channel_init_std_mode(a->tx, &std);
    std.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    if (err == ESP_OK) err = c->adc_address ? init_tdm_rx(a->rx, c) : i2s_channel_init_std_mode(a->rx, &std);
    if (err == ESP_OK) {
        const i2s_event_callbacks_t rx_events = {.on_recv_q_ovf = on_rx_overflow};
        const i2s_event_callbacks_t tx_events = {.on_send_q_ovf = on_tx_overflow};
        err = i2s_channel_register_event_callback(a->rx, &rx_events, a);
        if (err == ESP_OK) err = i2s_channel_register_event_callback(a->tx, &tx_events, a);
    }
    /* esp_codec_dev_open() stops both channels before it sets the format and
     * starts them again; running channels keep that stop valid. */
    if (err == ESP_OK) err = i2s_channel_enable(a->tx);
    if (err == ESP_OK) err = i2s_channel_enable(a->rx);
    xiaotai_err_t result = from_esp(err);
    if (result == XIAOTAI_OK) {
        audio_codec_i2s_cfg_t i2s = {.port = (uint8_t)c->i2s_port, .rx_handle = a->rx, .tx_handle = a->tx};
        audio_codec_i2c_cfg_t i2c = {
            .port = 0, .addr = (uint8_t)((c->address ? c->address : ES8311_CODEC_DEFAULT_ADDR >> 1) << 1),
            .bus_handle = xiaotai_i2c_bus_native(c->bus),
            .clock_speed_hz = (int)(c->i2c_hz ? c->i2c_hz : xiaotai_i2c_bus_hz(c->bus)),
        };
        if (!c->adc_address) a->data = audio_codec_new_i2s_data(&i2s);
        a->ctrl = audio_codec_new_i2c_ctrl(&i2c);
        a->gpio = audio_codec_new_gpio();
        if ((!c->adc_address && !a->data) || !a->ctrl || !a->gpio) result = XIAOTAI_ERR_NO_MEM;
    }
    if (result == XIAOTAI_OK) {
        es8311_codec_cfg_t codec = {
            .ctrl_if = a->ctrl, .gpio_if = a->gpio, .pa_pin = -1,
            .codec_mode = c->adc_address ? ESP_CODEC_DEV_WORK_MODE_DAC : ESP_CODEC_DEV_WORK_MODE_BOTH,
            .use_mclk = true, .mclk_div = c->mclk_multiple, .no_dac_ref = false,
            .hw_gain = {.pa_voltage = 5.0f, .codec_dac_voltage = 3.3f},
        };
        a->codec = es8311_codec_new(&codec);
        if (!a->codec) result = XIAOTAI_FAIL;
    }
    if (result == XIAOTAI_OK && c->adc_address) {
        result = start_codecs_direct(a);
    } else if (result == XIAOTAI_OK) {
        esp_codec_dev_cfg_t dev = {.dev_type = ESP_CODEC_DEV_TYPE_IN_OUT, .codec_if = a->codec, .data_if = a->data};
        a->device = esp_codec_dev_new(&dev);
        if (!a->device) result = XIAOTAI_ERR_NO_MEM;
    }
    if (result == XIAOTAI_OK && a->device) {
        esp_codec_dev_sample_info_t fs = {
            .bits_per_sample = 16, .channel = 2, .sample_rate = c->rate_hz, .mclk_multiple = c->mclk_multiple,
        };
        if (esp_codec_dev_open(a->device, &fs) != ESP_CODEC_DEV_OK ||
            esp_codec_dev_set_in_gain(a->device, (float)c->mic_gain_db) != ESP_CODEC_DEV_OK)
            result = XIAOTAI_FAIL;
    }
    a->last_error = result;
    if (result != XIAOTAI_OK) {
        /* A channel is deleted only when stopped; on this path either may run. */
        if (a->tx) i2s_channel_disable(a->tx);
        if (a->rx) i2s_channel_disable(a->rx);
        teardown(a);
        return result;
    }
    a->running = true;
    ++a->opens;
    return XIAOTAI_OK;
}

static void stop_if_idle(es8311_t *a)
{
    if (a->input_open || a->output_open || !a->running) return;
    if (a->device) {
        esp_codec_dev_close(a->device);
    } else {
        (void)a->adc->enable(a->adc, false);
        (void)a->codec->enable(a->codec, false);
    }
    /* A channel is deleted only when stopped (the esp_codec_dev path stopped them already). */
    if (!a->device) {
        i2s_channel_disable(a->tx);
        i2s_channel_disable(a->rx);
    }
    teardown(a);
}

/* ---- capture ---- */

static xiaotai_err_t input_open(void *self)
{
    es8311_t *a = self;
    const xiaotai_err_t err = start(a);
    if (err == XIAOTAI_OK) a->input_open = true;
    return err;
}

static xiaotai_err_t input_read(void *self, void *data, size_t capacity, size_t *size)
{
    es8311_t *a = self;
    if (size) *size = 0;
    if (!a->input_open) return XIAOTAI_ERR_INVALID_STATE;
    if (!data || !size || !capacity || capacity % (capture_slots(a) * sizeof(int16_t))) return XIAOTAI_ERR_INVALID_ARG;
    size_t done = 0;
    while (done < capacity) {
        size_t got = 0;
        const esp_err_t err = i2s_channel_read(a->rx, (uint8_t *)data + done, capacity - done, &got, READ_TIMEOUT_MS);
        done += got;
        if (err == ESP_ERR_TIMEOUT && !got) return XIAOTAI_ERR_TIMEOUT;
        if (err != ESP_OK && err != ESP_ERR_TIMEOUT) {
            ++a->rx_errors;
            return from_esp(err);
        }
    }
    *size = done;
    return XIAOTAI_OK;
}

static xiaotai_err_t input_close(void *self)
{
    es8311_t *a = self;
    a->input_open = false;
    stop_if_idle(a);
    return XIAOTAI_OK;
}

static xiaotai_err_t input_set_gain(void *self, int8_t gain_db)
{
    es8311_t *a = self;
    if (gain_db < 0 || gain_db > GAIN_MAX_DB) return XIAOTAI_ERR_INVALID_ARG;
    a->config.mic_gain_db = gain_db;
    a->input.info.gain_db = gain_db;
    if (!a->running) return XIAOTAI_OK;
    if (!a->device) return from_codec(a->adc->set_mic_channel_gain(a->adc, ADC_MICS, (float)gain_db));
    return esp_codec_dev_set_in_gain(a->device, (float)gain_db) == ESP_CODEC_DEV_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static void input_stats(void *self, xiaotai_audio_stats_t *stats)
{
    const es8311_t *a = self;
    if (stats) *stats = (xiaotai_audio_stats_t){.overruns = a->rx_overruns, .errors = a->rx_errors};
}

/* ---- playback ---- */

static es8311_t *of_output(void *self) { return self; }

static xiaotai_err_t output_open(void *self)
{
    es8311_t *a = of_output(self);
    xiaotai_err_t err = start(a);
    /* Capture can keep the device running after a failed amplifier shutdown.
     * In that case start() did not confirm the amplifier is off. */
    if (err == XIAOTAI_OK && !a->output_open && (!a->amp_known || a->amp_on))
        err = set_amp(a, false);
    if (err == XIAOTAI_OK) a->output_open = true;
    return err;
}

static xiaotai_err_t output_write(void *self, void *data, size_t size)
{
    es8311_t *a = of_output(self);
    if (!a->output_open) return XIAOTAI_ERR_INVALID_STATE;
    if (!data || !size || size % 4u || size / 4u > a->output.info.max_write_frames) return XIAOTAI_ERR_INVALID_ARG;
    size_t written = 0;
    const esp_err_t err = i2s_channel_write(a->tx, data, size, &written, READ_TIMEOUT_MS);
    if (err != ESP_OK || written != size) {
        ++a->tx_errors;
        return err == ESP_OK ? XIAOTAI_ERR_TIMEOUT : from_esp(err);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t output_set_volume(void *self, uint8_t percent)
{
    es8311_t *a = of_output(self);
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!a->running) return XIAOTAI_ERR_INVALID_STATE;
    if (!a->device) return from_codec(a->codec->set_vol(a->codec, percent ? ((float)percent - 100.0f) * 0.5f : -96.0f));
    return esp_codec_dev_set_out_vol(a->device, percent) == ESP_CODEC_DEV_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t output_set_muted(void *self, bool muted)
{
    es8311_t *a = of_output(self);
    if (!a->running) return XIAOTAI_ERR_INVALID_STATE;
    if (!a->device) return from_codec(a->codec->mute(a->codec, muted));
    return esp_codec_dev_set_out_mute(a->device, muted) == ESP_CODEC_DEV_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t output_set_enabled(void *self, bool enabled)
{
    es8311_t *a = of_output(self);
    if (!a->output_open) return XIAOTAI_ERR_INVALID_STATE;
    if (a->amp_known && enabled == a->amp_on) return XIAOTAI_OK;
    const xiaotai_err_t err = set_amp(a, enabled);
    if (err != XIAOTAI_OK) return err;
    if (enabled && a->config.amp_enable_ms && (a->config.amp_pin >= 0 || a->config.amp))
        vTaskDelay(pdMS_TO_TICKS(a->config.amp_enable_ms));
    return XIAOTAI_OK;
}

static size_t output_flush_frames(void *self)
{
    const es8311_t *a = of_output(self);
    return (size_t)a->config.dma_descriptors * a->config.dma_frames + a->config.dma_frames;
}

static xiaotai_err_t output_close(void *self)
{
    es8311_t *a = of_output(self);
    const xiaotai_err_t err = set_amp(a, false);
    a->output_open = false;
    stop_if_idle(a);
    return err;
}

static void output_stats(void *self, xiaotai_audio_stats_t *stats)
{
    const es8311_t *a = of_output(self);
    if (stats) *stats = (xiaotai_audio_stats_t){.overruns = a->tx_underruns, .errors = a->tx_errors};
}

xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *config,
                                          const xiaotai_audio_input_t **input,
                                          const xiaotai_audio_output_t **output)
{
    if (!config || !config->bus || !input || !output || !config->rate_hz || !config->group ||
        config->mic_gain_db < 0 || config->mic_gain_db > GAIN_MAX_DB || config->address > 0x7f ||
        config->adc_address > 0x7f)
        return XIAOTAI_ERR_INVALID_ARG;
    es8311_t *a = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*a));
    if (!a) return XIAOTAI_ERR_NO_MEM;
    a->config = *config;
    if (!a->config.mclk_multiple) a->config.mclk_multiple = 256;
    if (!a->config.dma_descriptors) a->config.dma_descriptors = 6;
    if (!a->config.dma_frames) a->config.dma_frames = 240;
    const uint16_t block = a->config.dma_frames;
    a->input = (xiaotai_audio_input_t){
        .desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = config->rate_hz, .channels = 2,
                 .roles = {XIAOTAI_CHANNEL_MIC, XIAOTAI_CHANNEL_REFERENCE}},
        .info = {.gain_db = config->mic_gain_db, .gain_min_db = 0, .gain_max_db = GAIN_MAX_DB, .gain_step_db = 1,
                 .echo_coupling_db = XIAOTAI_AUDIO_COUPLING_UNKNOWN, .group = config->group, .settle_ms = 100,
                 .read_timeout_ms = READ_TIMEOUT_MS, .block_frames = block},
        .open = input_open, .read = input_read, .close = input_close, .set_gain_db = input_set_gain,
        .stats = input_stats, .self = a,
    };
    a->output = (xiaotai_audio_output_t){
        .desc = {.encoding = XIAOTAI_CODEC_PCM16, .rate_hz = config->rate_hz, .channels = 2,
                 .roles = {XIAOTAI_CHANNEL_LEFT, XIAOTAI_CHANNEL_RIGHT}},
        .info = {.latency_ms = (uint16_t)((uint32_t)a->config.dma_descriptors * block * 1000u / config->rate_hz),
                 .enable_ms = config->amp_enable_ms, .max_write_frames = block, .group = config->group,
                 .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = output_open, .write = output_write, .set_volume = output_set_volume,
        .set_muted = output_set_muted, .set_enabled = output_set_enabled, .flush_frames = output_flush_frames,
        .close = output_close, .stats = output_stats, .self = a,
    };
    if (config->adc_address) {
        /* ES7210 wire order MIC1, MIC3, MIC2, MIC4. */
        a->input.desc.channels = ADC_SLOTS;
        a->input.desc.roles[0] = XIAOTAI_CHANNEL_MIC;
        a->input.desc.roles[1] = XIAOTAI_CHANNEL_REFERENCE;
        a->input.desc.roles[2] = XIAOTAI_CHANNEL_MIC;
        a->input.desc.roles[3] = XIAOTAI_CHANNEL_UNUSED;
    }
    *input = &a->input;
    *output = &a->output;
    return XIAOTAI_OK;
}

void xiaotai_audio_es8311_report(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!input || !write) return;
    const es8311_t *a = input->self;
    char line[224], adc[32] = "";
    if (a->config.adc_address) snprintf(adc, sizeof(adc), " + es7210 at 0x%02x", (unsigned)a->config.adc_address);
    snprintf(line, sizeof(line), "audio es8311 at 0x%02x%s, i2s%d %u Hz x%u: %s (opens %u, last 0x%x), "
             "capture overruns %u errors %u, playback underruns %u errors %u",
             (unsigned)(a->config.address ? a->config.address : ES8311_CODEC_DEFAULT_ADDR >> 1), adc,
             a->config.i2s_port, (unsigned)a->config.rate_hz, (unsigned)capture_slots(a), a->running ? "running" : "stopped", (unsigned)a->opens,
             (unsigned)a->last_error, (unsigned)a->rx_overruns, (unsigned)a->rx_errors,
             (unsigned)a->tx_underruns, (unsigned)a->tx_errors);
    write(ctx, line);
}
