// SPDX-License-Identifier: MIT
/* Board audio assembly. IDF owns pin routing, I2S setup and AW88298.
 * Both streams run through the port PCM channel. The shared I2C bus
 * serializes register access with camera, touch and expander operations. */
#include "../es8311/es8311.h"
#include "../es7210/es7210.h"
#include "i2c_bus_esp.h"
#include "audio_pcm.h"
#include "xiaotai/port/gpio.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/drivers/audio_aw88298.h"

#include <stdio.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_log.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "es7210_adc.h"
#include "esp_codec_dev_defaults.h"

#define AUDIO_LOG_TAG "audio_codec"
#define CODEC_I2C_TIMEOUT_MS 100
#define READ_TIMEOUT_MS 100
#define ADC_SETTLE_MS 30
#define GAIN_MAX_DB 30
#define ADC_SLOTS 4U
/* ES7210 inputs that are microphones (MIC3 is the speaker loopback). */
#define ADC_MICS (ES7210_SEL_MIC1 | ES7210_SEL_MIC2)
#define ADC_REF_MIC ES7210_SEL_MIC3
#define ADC_REF_GAIN_DB 0.0f

/* Serialized audio_codec_ctrl_if_t embedded directly in audio_pair_t (zero heap
 * allocation) and backed by xiaotai_i2c_bus_esp_*: guarantees every
 * ES8311/ES7210 add_device, register transfer, and rm_device shares the same
 * per-bus mutex with touch/expander/camera and retains/retries any failed
 * rm_device handle inside xiaotai_i2c_bus_t. */
typedef struct {
    audio_codec_ctrl_if_t base;
    xiaotai_i2c_bus_t *bus;
    void *dev;
    uint8_t port;
    uint8_t addr;
    uint32_t hz;
    bool is_open;
    bool hold_aw_power;
} locked_i2c_ctrl_t;

typedef struct {
    xiaotai_audio_input_t input;
    xiaotai_audio_output_t output;
    xiaotai_audio_es8311_config_t config;
    i2s_chan_handle_t tx, rx;
    locked_i2c_ctrl_t ctrl_storage, adc_ctrl_storage;
    const audio_codec_ctrl_if_t *ctrl, *adc_ctrl;
    const audio_codec_if_t *codec, *adc;
    es8311_t dac;
    es7210_t capture;
    const xiaotai_pcm_ops_t *pcm;
    audio_pcm_route_t route;
    xiaotai_stream_t *playback, *record;
    xiaotai_loan_t *loan;
    const uint8_t *samples;
    uint32_t available;
    /* A timed-out read must survive caller buffer reuse. Reserve one maximum
     * IDF PCM block up front because the RT reader cannot allocate. */
    uint8_t prefix[4096];
    size_t saved;
    xiaotai_job_t *pending;
    bool tx_bound, rx_bound;
    bool input_open, output_open, running;
    bool codec_needs_stop, adc_needs_stop;
    bool rx_first_read;
    uint32_t rx_open_overruns;
    bool amp_known, amp_on;
    bool aw88298, muted;
    uint8_t amp_gain_db;
    /* Keep the pin driven off between streams. GPIO close would reset it. */
    const xiaotai_gpio_ops_t *gpio;
    xiaotai_gpio_t *amp_pin;
    uint8_t resolved_adc_address;
    xiaotai_err_t last_error;
    volatile uint32_t rx_overruns, tx_underruns;
    uint32_t rx_errors, tx_errors, opens;
    uint8_t tx_data[]; /* retained until wait or cancel succeeds */
} audio_pair_t;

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
    ++((audio_pair_t *)ctx)->rx_overruns;
    return false;
}

static IRAM_ATTR bool on_tx_overflow(i2s_chan_handle_t handle, i2s_event_data_t *event, void *ctx)
{
    (void)handle; (void)event;
    ++((audio_pair_t *)ctx)->tx_underruns;
    return false;
}

static xiaotai_err_t set_amp(audio_pair_t *a, bool on)
{
    xiaotai_err_t err = XIAOTAI_OK;
    if (a->aw88298) {
        if (a->codec && a->codec->mute(a->codec, !on || a->muted) != ESP_CODEC_DEV_OK)
            err = XIAOTAI_FAIL;
    } else if (a->config.amp_pin >= 0) {
        const uint32_t level = on != a->config.amp_active_low;
        if (!a->gpio) return XIAOTAI_ERR_INVALID_STATE;
        if (a->amp_pin)
            err = a->gpio->write(a->amp_pin, level, UINT32_MAX);
        else
            err = a->gpio->open(a->config.amp_pin, XIAOTAI_GPIO_OUTPUT, level, UINT32_MAX, &a->amp_pin);
    } else if (a->config.amp)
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

static bool uses_adc_list(const xiaotai_audio_es8311_config_t *c) { return c->adc_address_count > 0u; }

static bool has_adc(const xiaotai_audio_es8311_config_t *c) { return c->adc_address != 0u || uses_adc_list(c); }

static uint8_t capture_slots(const audio_pair_t *a) { return has_adc(&a->config) ? ADC_SLOTS : 2U; }

/* Physical TDM4 wire order on ES7210 is MIC1, MIC3, MIC2, MIC4. */
static int slot_to_es7210_mic(uint8_t slot)
{
    static const int map[ADC_SLOTS] = {
        ES7210_SEL_MIC1, /* slot 0 */
        ES7210_SEL_MIC3, /* slot 1 */
        ES7210_SEL_MIC2, /* slot 2 */
        ES7210_SEL_MIC4, /* slot 3 */
    };
    return slot < ADC_SLOTS ? map[slot] : 0;
}

static int adc_mic_mask(const audio_pair_t *a)
{
    if (uses_adc_list(&a->config)) return slot_to_es7210_mic(a->config.mic_slot);
    return ADC_MICS;
}

static int adc_ref_mask(const audio_pair_t *a)
{
    if (uses_adc_list(&a->config)) return slot_to_es7210_mic(a->config.reference_slot);
    return ADC_REF_MIC;
}

static xiaotai_err_t resolve_adc_address(audio_pair_t *a)
{
    const xiaotai_audio_es8311_config_t *c = &a->config;
    if (!uses_adc_list(c)) {
        a->resolved_adc_address = c->adc_address;
        return XIAOTAI_OK;
    }
    xiaotai_err_t err = XIAOTAI_ERR_NOT_FOUND;
    for (uint8_t i = 0u; i < c->adc_address_count; ++i) {
        const uint8_t addr = c->adc_addresses[i];
        const xiaotai_err_t probe_err = xiaotai_i2c_bus_probe(c->bus, addr);
        if (probe_err == XIAOTAI_OK) {
            a->resolved_adc_address = addr;
            return XIAOTAI_OK;
        }
        if (probe_err != XIAOTAI_ERR_NOT_FOUND) err = probe_err;
    }
    a->resolved_adc_address = 0u;
    return err;
}

static xiaotai_err_t from_codec(int err) { return err == ESP_CODEC_DEV_OK ? XIAOTAI_OK : XIAOTAI_FAIL; }

static int locked_ctrl_open(const audio_codec_ctrl_if_t *ctrl, void *cfg, int cfg_size)
{
    (void)cfg;
    (void)cfg_size;
    if (!ctrl) return ESP_CODEC_DEV_INVALID_ARG;
    locked_i2c_ctrl_t *c = (locked_i2c_ctrl_t *)ctrl;
    if (c->is_open && c->dev) return ESP_CODEC_DEV_OK;
    if (!c->bus) return ESP_CODEC_DEV_INVALID_ARG;
    const xiaotai_err_t err = xiaotai_i2c_bus_esp_add_device(c->bus, (uint8_t)(c->addr >> 1), c->hz, &c->dev);
    if (err != XIAOTAI_OK) return ESP_CODEC_DEV_DRV_ERR;
    c->is_open = true;
    return ESP_CODEC_DEV_OK;
}

static bool locked_ctrl_is_open(const audio_codec_ctrl_if_t *ctrl)
{
    return ctrl && ((const locked_i2c_ctrl_t *)ctrl)->is_open;
}

static int locked_ctrl_read_reg(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len)
{
    if (!ctrl || !data || reg_len < 1 || reg_len > 2 || data_len <= 0) return ESP_CODEC_DEV_INVALID_ARG;
    const locked_i2c_ctrl_t *c = (const locked_i2c_ctrl_t *)ctrl;
    if (!c->is_open || !c->dev) return ESP_CODEC_DEV_WRONG_STATE;
    uint8_t addr_data[2] = {0};
    if (reg_len > 1) {
        addr_data[0] = (uint8_t)(reg >> 8);
        addr_data[1] = (uint8_t)(reg & 0xff);
    } else {
        addr_data[0] = (uint8_t)(reg & 0xff);
    }
    const xiaotai_err_t err = xiaotai_i2c_bus_esp_transmit_receive(c->bus, c->dev, addr_data, (size_t)reg_len,
                                                                   (uint8_t *)data, (size_t)data_len,
                                                                   CODEC_I2C_TIMEOUT_MS);
    if (err != XIAOTAI_OK) {
        ESP_LOGE(AUDIO_LOG_TAG, "i2c read_reg dev 0x%02x reg 0x%x failed (0x%x)", (unsigned)c->addr, (unsigned)reg,
                 (unsigned)err);
        return ESP_CODEC_DEV_READ_FAIL;
    }
    return ESP_CODEC_DEV_OK;
}

static int locked_ctrl_write_reg(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len)
{
    if (!ctrl || (data_len > 0 && !data) || reg_len < 1 || reg_len > 2 || data_len < 0) {
        return ESP_CODEC_DEV_INVALID_ARG;
    }
    const locked_i2c_ctrl_t *c = (const locked_i2c_ctrl_t *)ctrl;
    if (!c->is_open || !c->dev) return ESP_CODEC_DEV_WRONG_STATE;
    const int len = reg_len + data_len;
    uint8_t write_data[16];
    if (len > (int)sizeof(write_data)) return ESP_CODEC_DEV_NOT_SUPPORT;
    int idx = 0;
    if (reg_len > 1) {
        write_data[idx++] = (uint8_t)(reg >> 8);
        write_data[idx++] = (uint8_t)(reg & 0xff);
    } else {
        write_data[idx++] = (uint8_t)(reg & 0xff);
    }
    if (data_len > 0) memcpy(write_data + idx, data, (size_t)data_len);
    /* esp_codec_dev's AW88298 constructor writes power-on and HMUTE=0
     * before returning a codec handle. Hold both gates on the wire until
     * mute(true) can be issued through the codec, even on a partial open. */
    if (c->hold_aw_power && reg_len == 1 && data_len == 2) {
        if (reg == 0x04) write_data[2] |= 0x03; /* AMPPD, PWDN */
        if (reg == 0x05) write_data[2] |= 0x10; /* HMUTE */
    }
    const xiaotai_err_t err = xiaotai_i2c_bus_esp_transmit(c->bus, c->dev, write_data, (size_t)len,
                                                           CODEC_I2C_TIMEOUT_MS);
    if (err != XIAOTAI_OK) {
        ESP_LOGE(AUDIO_LOG_TAG, "i2c write_reg dev 0x%02x reg 0x%x failed (0x%x)", (unsigned)c->addr, (unsigned)reg,
                 (unsigned)err);
        return ESP_CODEC_DEV_WRITE_FAIL;
    }
    return ESP_CODEC_DEV_OK;
}

static int locked_ctrl_get_info(const audio_codec_ctrl_if_t *ctrl, audio_codec_ctrl_info_t *info)
{
    if (!ctrl || !info) return ESP_CODEC_DEV_INVALID_ARG;
    const locked_i2c_ctrl_t *c = (const locked_i2c_ctrl_t *)ctrl;
    info->type = AUDIO_CODEC_CTRL_I2C;
    info->i2c.addr = c->addr;
    info->i2c.port = c->port;
    return ESP_CODEC_DEV_OK;
}

static int locked_ctrl_close(const audio_codec_ctrl_if_t *ctrl)
{
    if (!ctrl) return ESP_CODEC_DEV_INVALID_ARG;
    locked_i2c_ctrl_t *c = (locked_i2c_ctrl_t *)ctrl;
    xiaotai_err_t err = XIAOTAI_OK;
    if (c->dev) {
        /* Ownership transfers to bus (retained & retried on failure). */
        err = xiaotai_i2c_bus_esp_rm_device(c->bus, c->dev);
        c->dev = NULL;
    }
    c->is_open = false;
    return err == XIAOTAI_OK ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_DRV_ERR;
}

static const audio_codec_ctrl_if_t *locked_i2c_ctrl_init(locked_i2c_ctrl_t *c, xiaotai_i2c_bus_t *bus,
                                                         uint8_t addr_8bit, uint32_t hz)
{
    if (!c || !bus) return NULL;
    memset(c, 0, sizeof(*c));
    const int port = xiaotai_i2c_bus_port(bus);
    c->base.open = locked_ctrl_open;
    c->base.is_open = locked_ctrl_is_open;
    c->base.read_reg = locked_ctrl_read_reg;
    c->base.write_reg = locked_ctrl_write_reg;
    c->base.get_info = locked_ctrl_get_info;
    c->base.close = locked_ctrl_close;
    c->bus = bus;
    c->port = (uint8_t)(port >= 0 ? port : 0);
    c->addr = addr_8bit;
    c->hz = hz ? hz : xiaotai_i2c_bus_hz(bus);
    if (locked_ctrl_open(&c->base, NULL, 0) != ESP_CODEC_DEV_OK) {
        memset(c, 0, sizeof(*c));
        return NULL;
    }
    return &c->base;
}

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

/* Setting PCM16 in the codec selects 32fs. The two 32-bit TX slots share
 * 64fs with TDM4, so change only I2SBCK after both chips are configured. */
static xiaotai_err_t aw_shared_clock(const audio_codec_ctrl_if_t *ctrl)
{
    uint8_t value[2], actual[2];
    if (ctrl->read_reg(ctrl, 0x06, 1, value, 2) != ESP_CODEC_DEV_OK) return XIAOTAI_FAIL;
    value[1] = (uint8_t)((value[1] & ~0x30u) | 0x20u);
    if (ctrl->write_reg(ctrl, 0x06, 1, value, 2) != ESP_CODEC_DEV_OK ||
        ctrl->read_reg(ctrl, 0x06, 1, actual, 2) != ESP_CODEC_DEV_OK)
        return XIAOTAI_FAIL;
    return memcmp(value, actual, sizeof(value)) ? XIAOTAI_ERR_INVALID_RESPONSE : XIAOTAI_OK;
}

/* Borrow an already serialized device at its configured bus speed. */
static int transfer(xiaotai_i2c_t *handle, uint32_t address, const uint8_t *tx, uint32_t n,
                    uint8_t *rx, uint32_t count, uint32_t ms)
{
    locked_i2c_ctrl_t *c = (locked_i2c_ctrl_t *)handle;
    if (!c->dev || address != (c->addr >> 1)) return XIAOTAI_ERR_INVALID_ARG;
    int timeout = ms < CODEC_I2C_TIMEOUT_MS ? (int)ms : CODEC_I2C_TIMEOUT_MS;
    return count ? xiaotai_i2c_bus_esp_transmit_receive(c->bus, c->dev, tx, n, rx, count, timeout)
                 : xiaotai_i2c_bus_esp_transmit(c->bus, c->dev, tx, n, timeout);
}

static const xiaotai_chip_cap_t *query(uint32_t id)
{
    static const xiaotai_i2c_ops_t ops = {.transfer = transfer};
    static const xiaotai_chip_cap_t cap = {
        .struct_size = sizeof(cap), .id = XIAOTAI_CHIP_I2C, .major = XIAOTAI_I2C_API_VERSION_MAJOR,
        .limit = 2, .ops_size = sizeof(ops), .ops = &ops,
    };
    return id == XIAOTAI_CHIP_I2C ? &cap : NULL;
}

static void gains(const audio_pair_t *a, int db, int values[4])
{
    const int mics = adc_mic_mask(a);
    for (int i = 0; i < 4; ++i) values[i] = (mics & (1 << i)) ? 2 * (db / 3 * 3) : 0;
}

/* The public AW88298 factory also supports non-board rates (e.g. 8 kHz).
 * The portable ES7210 clock table only covers the generated 16 kHz profile. */
static int other_rate_adc(audio_pair_t *a)
{
    const xiaotai_audio_es8311_config_t *c = &a->config;
    es7210_codec_cfg_t adc = {
        .ctrl_if = a->adc_ctrl, .mic_selected = ES7210_SEL_MIC1 | ES7210_SEL_MIC2 | ES7210_SEL_MIC3 | ES7210_SEL_MIC4,
        .mclk_src = ES7210_MCLK_FROM_PAD, .mclk_div = c->mclk_multiple,
    };
    a->adc = es7210_codec_new(&adc);
    if (!a->adc) return XIAOTAI_FAIL;
    esp_codec_dev_sample_info_t in = {.bits_per_sample = 16, .channel = ADC_SLOTS, .sample_rate = c->rate_hz,
                                      .mclk_multiple = c->mclk_multiple};
    int err = from_codec(a->adc->set_fs(a->adc, &in));
    if (!err) {
        a->adc_needs_stop = true;
        err = from_codec(a->adc->enable(a->adc, true));
    }
    if (!err) err = from_codec(a->adc->set_mic_channel_gain(a->adc, adc_mic_mask(a), (float)c->mic_gain_db));
    if (!err) err = from_codec(a->adc->set_mic_channel_gain(a->adc, adc_ref_mask(a), ADC_REF_GAIN_DB));
    return err;
}

static int start_adc(audio_pair_t *a)
{
    const xiaotai_audio_es8311_config_t *c = &a->config;
    int err = resolve_adc_address(a);
    if (err) return err;
    const uint8_t address = a->resolved_adc_address;
    a->adc_ctrl = locked_i2c_ctrl_init(&a->adc_ctrl_storage, c->bus, (uint8_t)(address << 1), c->i2c_hz);
    if (!a->adc_ctrl) return XIAOTAI_ERR_NO_MEM;
    if (c->rate_hz != 16000) return other_rate_adc(a);
    es7210_config_t adc = {
        .address = address, .rate_hz = c->rate_hz, .mclk_hz = c->rate_hz * c->mclk_multiple,
        .sclk_hz = c->rate_hz * 64, .bits = 16, .format = ES7210_TDM_I2S,
        .mask = adc_mic_mask(a) | adc_ref_mask(a),
    };
    gains(a, c->mic_gain_db, adc.gain_half_db);
    err = es7210_driver.open(&a->capture, query, (xiaotai_i2c_t *)&a->adc_ctrl_storage, &adc, UINT32_MAX);
    return err ? err : es7210_mute(&a->capture, false, UINT32_MAX);
}

static int start_output(audio_pair_t *a)
{
    const xiaotai_audio_es8311_config_t *c = &a->config;
    if (a->aw88298) {
        esp_codec_dev_sample_info_t out = {.bits_per_sample = 16, .channel = 2, .sample_rate = c->rate_hz,
                                           .mclk_multiple = c->mclk_multiple};
        int err = from_codec(a->codec->mute(a->codec, true));
        if (err) return err;
        a->ctrl_storage.hold_aw_power = false;
        err = from_codec(a->codec->set_fs(a->codec, &out));
        if (err) return err;
        a->codec_needs_stop = true;
        return from_codec(a->codec->enable(a->codec, true));
    }
    const es8311_config_t dac = {
        .address = c->address ? c->address : 0x18, .rate_hz = c->rate_hz,
        .external_mclk_hz = c->rate_hz * c->mclk_multiple, .bits = 16, .format = ES8311_PHILIPS,
        .mode = has_adc(c) ? ES8311_DAC : ES8311_BOTH, .settle_ms = 10,
    };
    int err = es8311_driver.open(&a->dac, query, (xiaotai_i2c_t *)&a->ctrl_storage, &dac, UINT32_MAX);
    if (!err && !has_adc(c)) err = es8311_gain(&a->dac, c->mic_gain_db / 6 * 6, UINT32_MAX);
    if (!err && !has_adc(c)) err = es8311_adc_mute(&a->dac, false, UINT32_MAX);
    return err ? err : es8311_dac_mute(&a->dac, false, UINT32_MAX);
}

static xiaotai_err_t first_error(xiaotai_err_t first, xiaotai_err_t next)
{
    return first != XIAOTAI_OK ? first : next;
}

static xiaotai_err_t stop_codec(const audio_codec_if_t *codec, bool *needs_stop)
{
    if (!*needs_stop) return XIAOTAI_OK;
    if (codec->enable(codec, false) != ESP_CODEC_DEV_OK) return XIAOTAI_FAIL;
    *needs_stop = false;
    return XIAOTAI_OK;
}

static int open_pcm(audio_pair_t *a, bool rx)
{
    const xiaotai_stream_config_t cfg = {
        .struct_size = sizeof(cfg), .mode = rx ? XIAOTAI_PCM_CAPTURE : XIAOTAI_PCM_PLAYBACK,
        .format = XIAOTAI_FORMAT_S16LE, .rate_hz = a->config.rate_hz, .channels = rx ? capture_slots(a) : 2,
    };
    bool *bound = rx ? &a->rx_bound : &a->tx_bound;
    if (!*bound) {
        int err = a->route(cfg.mode, rx ? a->rx : a->tx, cfg.rate_hz, cfg.channels);
        if (err) return err;
        *bound = true;
    }
    uint32_t alignment;
    return a->pcm->open(&cfg, rx ? &a->record : &a->playback, &alignment);
}

static int release_samples(audio_pair_t *a)
{
    if (a->loan) {
        int err = a->pcm->release(a->loan);
        if (err) return err;
        a->loan = NULL;
        a->available = 0;
    }
    return 0;
}

static int close_capture(audio_pair_t *a)
{
    int release = release_samples(a);
    if (release || !a->record) return release;
    int err = a->pcm->close(a->record, READ_TIMEOUT_MS);
    if (!err) a->record = NULL;
    return err;
}

static int cancel_pending(audio_pair_t *a)
{
    if (!a->pending) return XIAOTAI_OK;
    int err = a->pcm->cancel(a->pending, 0);
    if (!err) a->pending = NULL;
    return err;
}

static int release_channel(audio_pair_t *a, bool rx)
{
    i2s_chan_handle_t *channel = rx ? &a->rx : &a->tx;
    if (!*channel) return 0;
    bool *bound = rx ? &a->rx_bound : &a->tx_bound;
    if (rx) {
        int err = close_capture(a);
        if (err) return err;
    } else if (a->playback) {
        int err = cancel_pending(a);
        if (err) return err;
        err = a->pcm->close(a->playback, READ_TIMEOUT_MS);
        if (err) return err;
        a->playback = NULL;
    }
    if (*bound) {
        int err = a->route(rx ? XIAOTAI_PCM_CAPTURE : XIAOTAI_PCM_PLAYBACK, NULL, 0, 0);
        if (err) return err;
        *bound = false;
    }
    int err = i2s_del_channel(*channel);
    if (!err) *channel = NULL;
    return from_esp(err);
}

static xiaotai_err_t teardown(audio_pair_t *a)
{
    a->running = false;
    a->rx_first_read = false;
    /* Keep clocks and I2C endpoints until both chips are safely stopped. */
    int err = a->adc ? stop_codec(a->adc, &a->adc_needs_stop) : es7210_close(&a->capture, UINT32_MAX);
    err = first_error(err, a->aw88298 ? stop_codec(a->codec, &a->codec_needs_stop)
                                      : es8311_close(&a->dac, UINT32_MAX));
    if (err) return err;
    /* Unlike I2S delete, the codec interface destructors free even on error. */
    if (a->adc) err = from_codec(audio_codec_delete_codec_if(a->adc));
    if (a->adc_ctrl) {
        const int rc = locked_ctrl_close(a->adc_ctrl);
        if (rc != ESP_CODEC_DEV_OK) {
            ESP_LOGE(AUDIO_LOG_TAG, "close adc i2c ctrl failed (%d)", rc);
            if (a->last_error == XIAOTAI_OK) a->last_error = XIAOTAI_FAIL;
        }
    }
    if (a->codec) err = first_error(err, from_codec(audio_codec_delete_codec_if(a->codec)));
    if (a->ctrl) {
        const int rc = locked_ctrl_close(a->ctrl);
        if (rc != ESP_CODEC_DEV_OK) {
            ESP_LOGE(AUDIO_LOG_TAG, "close codec i2c ctrl failed (%d)", rc);
            if (a->last_error == XIAOTAI_OK) a->last_error = XIAOTAI_FAIL;
        }
    }
    a->adc = NULL;
    a->adc_ctrl = NULL;
    a->codec = NULL;
    a->ctrl = NULL;
    a->resolved_adc_address = 0u;
    err = first_error(err, release_channel(a, true));
    return first_error(err, release_channel(a, false));
}

static xiaotai_err_t stop_if_idle(audio_pair_t *a, xiaotai_err_t first)
{
    if (!a->input_open && !a->output_open)
        first = first_error(first, teardown(a));
    if (first != XIAOTAI_OK) a->last_error = first;
    return first;
}

/* Starts the codec and both directions; the amplifier stays off. */
static xiaotai_err_t start(audio_pair_t *a)
{
    if (!a->pcm) return XIAOTAI_ERR_INVALID_STATE;
    if (a->running) return XIAOTAI_OK;
    if (a->tx || a->rx) {
        const xiaotai_err_t pending = stop_if_idle(a, XIAOTAI_OK);
        if (pending != XIAOTAI_OK) return pending;
    }
    const xiaotai_audio_es8311_config_t *c = &a->config;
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
    const bool tdm_adc = has_adc(c);
    std.clk_cfg.mclk_multiple = (i2s_mclk_multiple_t)c->mclk_multiple;
    if (tdm_adc) {
        /* 2 x 32 bits on the wire, as long as the ES7210's 4 x 16-bit frame. */
        std.slot_cfg.slot_bit_width = I2S_SLOT_BIT_WIDTH_32BIT;
        std.slot_cfg.ws_width = 32;
        std.gpio_cfg.din = I2S_GPIO_UNUSED;
    }
    if (err == ESP_OK) err = i2s_channel_init_std_mode(a->tx, &std);
    std.gpio_cfg.mclk = I2S_GPIO_UNUSED;
    if (err == ESP_OK) err = tdm_adc ? init_tdm_rx(a->rx, c) : i2s_channel_init_std_mode(a->rx, &std);
    if (err == ESP_OK) {
        const i2s_event_callbacks_t rx_events = {.on_recv_q_ovf = on_rx_overflow};
        const i2s_event_callbacks_t tx_events = {.on_send_q_ovf = on_tx_overflow};
        err = i2s_channel_register_event_callback(a->rx, &rx_events, a);
        if (err == ESP_OK) err = i2s_channel_register_event_callback(a->tx, &tx_events, a);
    }
    int result = from_esp(err);
    if (!result) result = open_pcm(a, false);
    if (!result) {
        const uint8_t address = c->address ? c->address : 0x18;
        a->ctrl = locked_i2c_ctrl_init(&a->ctrl_storage, c->bus, (uint8_t)(address << 1), c->i2c_hz);
        if (!a->ctrl) result = XIAOTAI_ERR_NO_MEM;
    }
    if (result == XIAOTAI_OK && a->aw88298) {
#ifdef CONFIG_CODEC_AW88298_SUPPORT
        a->ctrl_storage.hold_aw_power = true;
        aw88298_codec_cfg_t amp = {
            .ctrl_if = a->ctrl, .reset_pin = -1, .hw_gain.pa_gain = (float)a->amp_gain_db,
        };
        a->codec = aw88298_codec_new(&amp);
        if (!a->codec) result = XIAOTAI_FAIL;
#else
        result = XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    }
    if (!result) result = start_output(a);
    if (!result && tdm_adc) result = start_adc(a);
    if (!result && a->aw88298) result = aw_shared_clock(a->ctrl);
    if (!result) {
        if (tdm_adc) xiaotai_delay_ms(ADC_SETTLE_MS);
        a->rx_open_overruns = a->rx_overruns;
        result = open_pcm(a, true);
    }
    a->last_error = result;
    if (result != XIAOTAI_OK) return stop_if_idle(a, result);
    a->running = true;
    ++a->opens;
    return XIAOTAI_OK;
}

/* ---- capture ---- */

static xiaotai_err_t input_open(void *self)
{
    audio_pair_t *a = self;
    const xiaotai_err_t err = start(a);
    if (err == XIAOTAI_OK) {
        if (!a->input_open) a->rx_first_read = has_adc(&a->config);
        a->input_open = true;
    }
    return err;
}

static xiaotai_err_t input_read(void *self, void *data, size_t capacity, size_t *size)
{
    audio_pair_t *a = self;
    if (size) *size = 0;
    if (!a->input_open) return XIAOTAI_ERR_INVALID_STATE;
    if (!data || !size || !capacity || capacity % (capture_slots(a) * sizeof(int16_t))) return XIAOTAI_ERR_INVALID_ARG;
    if (capacity > sizeof(a->prefix)) return XIAOTAI_ERR_INVALID_SIZE;
    const int64_t deadline = xiaotai_time_us() + 1000LL * a->input.info.read_timeout_ms;
    if (a->rx_first_read) {
        a->rx_first_read = false;
        /* If RX DMA overflowed during PA power-up or camera startup before the
         * first read, cycle RX alone (keeping TX clocks continuous) so capture
         * begins on a clean descriptor ring synced to the settled TDM4 stream. */
        if (!a->record || a->rx_overruns != a->rx_open_overruns) {
            int err = close_capture(a);
            if (!err) {
                a->rx_open_overruns = a->rx_overruns;
                err = open_pcm(a, true);
            }
            if (err) {
                a->rx_first_read = true;
                ++a->rx_errors;
                a->last_error = err;
                return err;
            }
        }
    }
    /* A port loan may span several caller blocks. Hold the unconsumed tail
     * until the next read, releasing it before a restart or final close. */
    size_t done = a->saved < capacity ? a->saved : capacity;
    if (done) {
        memcpy(data, a->prefix, done);
        a->saved -= done;
        if (a->saved) memmove(a->prefix, a->prefix + done, a->saved);
    }
    while (done < capacity) {
        if (!a->loan) {
            xiaotai_buffer_t b = {.struct_size = sizeof(b)};
            const int64_t left = deadline - xiaotai_time_us();
            int err = left <= 0 ? XIAOTAI_ERR_TIMEOUT :
                      a->pcm->acquire(a->record, &a->loan, &a->samples, &b, (uint32_t)(left / 1000));
            if (err == XIAOTAI_ERR_TIMEOUT && done) {
                memcpy(a->prefix, data, done);
                a->saved = done;
            }
            if (err) {
                if (err != XIAOTAI_ERR_TIMEOUT) ++a->rx_errors;
                return err;
            }
            a->available = b.bytes;
        }
        size_t n = capacity - done;
        if (n > a->available) n = a->available;
        memcpy((uint8_t *)data + done, a->samples, n);
        done += n;
        a->samples += n;
        a->available -= n;
        if (!a->available) {
            int err = release_samples(a);
            if (err) return err;
        }
    }
    *size = done;
    return XIAOTAI_OK;
}

static xiaotai_err_t input_close(void *self)
{
    audio_pair_t *a = self;
    a->saved = 0;
    a->input_open = false;
    a->rx_first_read = false;
    a->rx_open_overruns = a->rx_overruns;
    /* A failed mute can outlive teardown. Never touch an unopened amplifier. */
    xiaotai_err_t err = release_samples(a);
    if (!a->output_open && !a->amp_known && a->opens > 0u) err = first_error(err, set_amp(a, false));
    return stop_if_idle(a, err);
}

static xiaotai_err_t input_set_gain(void *self, int8_t gain_db)
{
    audio_pair_t *a = self;
    if (gain_db < 0 || gain_db > GAIN_MAX_DB) return XIAOTAI_ERR_INVALID_ARG;
    if (a->running) {
        int err;
        if (a->adc) err = from_codec(a->adc->set_mic_channel_gain(a->adc, adc_mic_mask(a), (float)gain_db));
        else if (has_adc(&a->config)) {
            int values[4];
            gains(a, gain_db, values);
            err = es7210_gain(&a->capture, values, UINT32_MAX);
        } else err = es8311_gain(&a->dac, gain_db / 6 * 6, UINT32_MAX);
        if (err) return err;
    }
    a->config.mic_gain_db = gain_db;
    a->input.info.gain_db = gain_db;
    return XIAOTAI_OK;
}

static void input_stats(void *self, xiaotai_audio_stats_t *stats)
{
    const audio_pair_t *a = self;
    if (stats) *stats = (xiaotai_audio_stats_t){.overruns = a->rx_overruns, .errors = a->rx_errors};
}

/* ---- playback ---- */

static audio_pair_t *of_output(void *self) { return self; }

static xiaotai_err_t output_open(void *self)
{
    audio_pair_t *a = of_output(self);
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
    audio_pair_t *a = of_output(self);
    if (!a->output_open) return XIAOTAI_ERR_INVALID_STATE;
    if (!data || !size || size % 4u || size / 4u > a->output.info.max_write_frames) return XIAOTAI_ERR_INVALID_ARG;
    const xiaotai_buffer_t b = {.struct_size = sizeof(b), .capacity = size, .bytes = size};
    int err = cancel_pending(a);
    if (!err) {
        memcpy(a->tx_data, data, size);
        xiaotai_job_t *job;
        err = a->pcm->submit(a->playback, a->tx_data, &b, NULL, NULL, 0, &job);
        if (!err) a->pending = job;
    }
    if (!err) {
        int result;
        uint32_t produced;
        err = a->pcm->wait(a->pending, READ_TIMEOUT_MS, &result, &produced);
        if (err) {
            int cancelled = cancel_pending(a);
            if (cancelled) err = cancelled;
        } else {
            a->pending = NULL;
            err = result;
        }
    }
    if (err) ++a->tx_errors;
    return err;
}

static xiaotai_err_t output_set_volume(void *self, uint8_t percent)
{
    audio_pair_t *a = of_output(self);
    if (percent > 100) return XIAOTAI_ERR_INVALID_ARG;
    if (!a->running) return XIAOTAI_ERR_INVALID_STATE;
    if (a->aw88298)
        return from_codec(a->codec->set_vol(a->codec, percent ? ((float)percent - 100.0f) * 0.5f : -96.0f));
    /* Preserve 0.5 dB steps and 5 V PA / 3.3 V DAC compensation (+3.6 dB). */
    return es8311_volume(&a->dac, percent ? (int)percent - 100 + 7 : -191, UINT32_MAX);
}

static xiaotai_err_t output_set_muted(void *self, bool muted)
{
    audio_pair_t *a = of_output(self);
    if (!a->running) return XIAOTAI_ERR_INVALID_STATE;
    if (a->aw88298) {
        if (!a->output_open) return XIAOTAI_ERR_INVALID_STATE;
        /* Mute and enable are independent requests sharing one hardware
         * bit. A failed mute must not lose a previously confirmed enable. */
        if (!a->amp_known) {
            const xiaotai_err_t err = set_amp(a, false);
            if (err != XIAOTAI_OK) return err;
        }
        if (a->amp_on && a->codec->mute(a->codec, muted) != ESP_CODEC_DEV_OK) {
            a->last_error = XIAOTAI_FAIL;
            return XIAOTAI_FAIL;
        }
        a->muted = muted;
        return XIAOTAI_OK;
    }
    return es8311_dac_mute(&a->dac, muted, UINT32_MAX);
}

static xiaotai_err_t output_set_enabled(void *self, bool enabled)
{
    audio_pair_t *a = of_output(self);
    if (!a->output_open) return XIAOTAI_ERR_INVALID_STATE;
    if (a->amp_known && enabled == a->amp_on) return XIAOTAI_OK;
    const xiaotai_err_t err = set_amp(a, enabled);
    if (err != XIAOTAI_OK) return err;
    if (enabled && a->config.amp_enable_ms && (a->config.amp_pin >= 0 || a->config.amp))
        xiaotai_delay_ms(a->config.amp_enable_ms);
    return XIAOTAI_OK;
}

static size_t output_flush_frames(void *self)
{
    const audio_pair_t *a = of_output(self);
    return (size_t)a->config.dma_descriptors * a->config.dma_frames + a->config.dma_frames;
}

static xiaotai_err_t output_close(void *self)
{
    audio_pair_t *a = of_output(self);
    xiaotai_err_t err = XIAOTAI_OK;
    if (a->output_open || !a->amp_known || a->amp_on) err = set_amp(a, false);
    a->output_open = false;
    return stop_if_idle(a, err);
}

static void output_stats(void *self, xiaotai_audio_stats_t *stats)
{
    const audio_pair_t *a = of_output(self);
    if (stats) *stats = (xiaotai_audio_stats_t){.overruns = a->tx_underruns, .errors = a->tx_errors};
}

xiaotai_err_t xiaotai_audio_bind_pcm(const xiaotai_audio_input_t *input, audio_pcm_binding_t binding)
{
    if (!input || input->open != input_open || !input->self || !binding.query || !binding.route)
        return XIAOTAI_ERR_INVALID_ARG;
    audio_pair_t *a = input->self;
    if (a->pcm) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_chip_cap_t *cap = binding.query(XIAOTAI_CHIP_PCM);
    const uint32_t duplex = XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK;
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_PCM ||
        cap->major != XIAOTAI_PCM_API_VERSION_MAJOR || (cap->features & duplex) != duplex ||
        cap->limit < 4 || !cap->ops || cap->ops_size < sizeof(xiaotai_pcm_ops_t))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_pcm_ops_t *pcm = cap->ops;
    if (!pcm->open || !pcm->acquire || !pcm->release || !pcm->submit || !pcm->wait || !pcm->cancel || !pcm->close)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (a->config.amp_pin >= 0) {
        const xiaotai_chip_cap_t *pins = binding.query(XIAOTAI_CHIP_GPIO);
        if (!pins || pins->struct_size < sizeof(*pins) || pins->id != XIAOTAI_CHIP_GPIO ||
            pins->major != XIAOTAI_GPIO_API_VERSION_MAJOR || !pins->ops || pins->ops_size < sizeof(xiaotai_gpio_ops_t))
            return XIAOTAI_ERR_NOT_SUPPORTED;
        const xiaotai_gpio_ops_t *gpio = pins->ops;
        if (!gpio->open || !gpio->write) return XIAOTAI_ERR_NOT_SUPPORTED;
        a->gpio = gpio;
    }
    a->pcm = pcm;
    a->route = binding.route;
    if (a->output.info.max_write_frames > cap->limit / 4)
        a->output.info.max_write_frames = cap->limit / 4;
    return XIAOTAI_OK;
}

static xiaotai_err_t create_pair(const xiaotai_audio_es8311_config_t *config, bool aw88298, uint8_t amp_gain_db,
                                 const xiaotai_audio_input_t **input, const xiaotai_audio_output_t **output)
{
    if (!config || !config->bus || !input || !output || !config->rate_hz || !config->group ||
        config->mic_gain_db < 0 || config->mic_gain_db > GAIN_MAX_DB || config->address > 0x7f ||
        config->adc_address > 0x7f || config->adc_address_count > 4u)
        return XIAOTAI_ERR_INVALID_ARG;
    const uint32_t hz = config->i2c_hz ? config->i2c_hz : xiaotai_i2c_bus_hz(config->bus);
    if (!hz || hz > 400000 || (!aw88298 && config->rate_hz != 16000) ||
        (config->rate_hz == 16000 && config->mclk_multiple && config->mclk_multiple != 256) ||
        (!aw88298 && config->address && config->address != 0x18 && config->address != 0x19) ||
        (config->adc_address && (config->adc_address < 0x40 || config->adc_address > 0x43)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (config->adc_address_count > 0u) {
        if (config->adc_address != 0u ||
            config->mic_slot >= ADC_SLOTS || config->reference_slot >= ADC_SLOTS ||
            config->mic_slot == config->reference_slot)
            return XIAOTAI_ERR_INVALID_ARG;
        uint8_t seen = 0u;
        for (uint8_t i = 0u; i < config->adc_address_count; ++i) {
            const uint8_t addr = config->adc_addresses[i];
            if (addr < 0x40u || addr > 0x43u || (aw88298 && addr == config->address))
                return XIAOTAI_ERR_INVALID_ARG;
            const uint8_t bit = (uint8_t)(1u << (addr - 0x40u));
            if (seen & bit) return XIAOTAI_ERR_INVALID_ARG;
            seen |= bit;
        }
    }
#ifndef CONFIG_CODEC_AW88298_SUPPORT
    if (aw88298) return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    const uint16_t block = config->dma_frames ? config->dma_frames : 240;
    audio_pair_t *a = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*a) + 4u * block);
    if (!a) return XIAOTAI_ERR_NO_MEM;
    a->config = *config;
    a->aw88298 = aw88298;
    a->amp_gain_db = amp_gain_db;
    if (!a->config.mclk_multiple) a->config.mclk_multiple = 256;
    if (!a->config.dma_descriptors) a->config.dma_descriptors = 6;
    a->config.dma_frames = block;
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
    } else if (uses_adc_list(config)) {
        a->input.desc.channels = ADC_SLOTS;
        for (uint8_t i = 0u; i < ADC_SLOTS; ++i) a->input.desc.roles[i] = XIAOTAI_CHANNEL_UNUSED;
        a->input.desc.roles[config->mic_slot] = XIAOTAI_CHANNEL_MIC;
        a->input.desc.roles[config->reference_slot] = XIAOTAI_CHANNEL_REFERENCE;
    }
    *input = &a->input;
    *output = &a->output;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_audio_es8311_create(const xiaotai_audio_es8311_config_t *config,
                                          const xiaotai_audio_input_t **input,
                                          const xiaotai_audio_output_t **output)
{
    return create_pair(config, false, 0, input, output);
}

xiaotai_err_t xiaotai_audio_aw88298_create(const xiaotai_audio_aw88298_config_t *c,
                                           const xiaotai_audio_input_t **input,
                                           const xiaotai_audio_output_t **output)
{
    if (!c || !c->adc_address_count || c->amp_gain_db > GAIN_MAX_DB) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_audio_es8311_config_t pair = {
        .bus = c->bus, .address = c->address ? c->address : 0x36, .i2c_hz = c->i2c_hz,
        .i2s_port = c->i2s_port, .mclk_pin = c->mclk_pin, .bclk_pin = c->bclk_pin, .ws_pin = c->ws_pin,
        .din_pin = c->din_pin, .dout_pin = c->dout_pin, .rate_hz = c->rate_hz, .mclk_multiple = c->mclk_multiple,
        .dma_descriptors = c->dma_descriptors, .dma_frames = c->dma_frames, .amp_pin = -1,
        .mic_gain_db = c->mic_gain_db, .group = c->group, .adc_address_count = c->adc_address_count,
        .mic_slot = c->mic_slot, .reference_slot = c->reference_slot,
    };
    memcpy(pair.adc_addresses, c->adc_addresses, sizeof(pair.adc_addresses));
    return create_pair(&pair, true, c->amp_gain_db, input, output);
}

static void report_pair(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!input || !write) return;
    const audio_pair_t *a = input->self;
    char line[224], adc[32] = "";
    if (a->config.adc_address)
        snprintf(adc, sizeof(adc), " + es7210 at 0x%02x", (unsigned)a->config.adc_address);
    else if (uses_adc_list(&a->config) && a->resolved_adc_address)
        snprintf(adc, sizeof(adc), " + es7210 at 0x%02x", (unsigned)a->resolved_adc_address);
    else if (uses_adc_list(&a->config))
        snprintf(adc, sizeof(adc), " + es7210 (probe)");
    snprintf(line, sizeof(line), "audio %s at 0x%02x%s, i2s%d %u Hz x%u: %s (opens %u, last 0x%x), "
             "capture overruns %u errors %u, playback underruns %u errors %u",
             a->aw88298 ? "aw88298" : "es8311",
             (unsigned)(a->config.address ? a->config.address : 0x18), adc,
             a->config.i2s_port, (unsigned)a->config.rate_hz, (unsigned)capture_slots(a),
             a->running ? "running" : (a->tx || a->rx) ? "cleanup pending" : "stopped", (unsigned)a->opens,
             (unsigned)a->last_error, (unsigned)a->rx_overruns, (unsigned)a->rx_errors,
             (unsigned)a->tx_underruns, (unsigned)a->tx_errors);
    write(ctx, line);
}

void xiaotai_audio_es8311_report(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    report_pair(input, write, ctx);
}

void xiaotai_audio_aw88298_report(const xiaotai_audio_input_t *input, xiaotai_hal_write_fn_t write, void *ctx)
{
    report_pair(input, write, ctx);
}
