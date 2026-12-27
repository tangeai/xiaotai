// SPDX-License-Identifier: MIT
/* Exercise the ESP-IDF playback vtable against a failing GPIO or board switch.
 * Track the lifetime of the shared I2S and codec handles independently of the
 * part itself, which normally lives until power-off. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "esp_codec_dev_defaults.h"
#include "es7210_adc.h"
#include "esp_codec_dev.h"
#include "i2c_bus_esp.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "audio_pcm.h"
#include "bus_idf.h"
#include "streams_idf.h"
#include "xiaotai/drivers/audio_aw88298.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/gpio.h"

enum { AMP_PIN = 10, ENABLE_MS = 120, ADC_SETTLE_MS = 30 };
static struct xiaotai_i2c_bus { int port; } bus;
static void *part;
static unsigned handles, audio_errors;
bool xiaotai_log_enabled(uint8_t level, const char *tag)
{
    assert(level == XIAOTAI_LOG_LEVEL_ERROR && !strcmp(tag, "audio_codec"));
    ++audio_errors;
    return false;
}

static struct {
    unsigned writes, delays, adc_settle_delays, configs;
    bool level, applied;
    xiaotai_err_t gpio_error;
    xiaotai_err_t board_error;
} amp;

typedef struct {
    i2s_chan_handle_t handle;
    bool enabled, tdm;
    esp_err_t enable_error, info_error, disable_error, delete_error;
    unsigned enables, disables, deletes;
    i2s_callback_t on_ovf;
    void *ovf_ctx;
} channel_t;

static struct {
    channel_t tx, rx;
    bool fail_remove, fail_gain, fail_close, fail_adc_stop, fail_codec_stop, fail_codec_delete;
    unsigned closes, adc_stops, codec_stops;
} fault;

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    assert(kind == XIAOTAI_MEM_INTERNAL && !part);
    part = calloc(count, size);
    return part;
}

static struct {
    unsigned probe_calls;
    uint8_t probed[16];
    uint8_t present_mask;      /* bit (addr - 0x40) for 0x40..0x43 */
    uint8_t timeout_mask;      /* bit (addr - 0x40) returning TIMEOUT */
    unsigned add_calls;
    uint8_t added[16];
} i2c_stub;

static struct {
    const audio_codec_ctrl_if_t *ctrl;
    unsigned constructors, enables, unmutes, writes, reads;
    int fail_reg;
    bool muted, corrupt, fail_mute, adc_ready;
    uint16_t reg06;
    int rate;
    float db;
    i2s_std_config_t tx;
    i2s_tdm_config_t rx;
} aw;

int xiaotai_i2c_bus_port(const xiaotai_i2c_bus_t *b) { return b ? b->port : -1; }
uint32_t xiaotai_i2c_bus_hz(const xiaotai_i2c_bus_t *b) { (void)b; return 100000; }
void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *b) { return b; }

xiaotai_err_t xiaotai_i2c_bus_probe(xiaotai_i2c_bus_t *b, uint8_t address)
{
    assert(b == &bus);
    if (i2c_stub.probe_calls < sizeof(i2c_stub.probed)) {
        i2c_stub.probed[i2c_stub.probe_calls] = address;
    }
    ++i2c_stub.probe_calls;
    if (address >= 0x40u && address <= 0x43u) {
        const uint8_t bit = (uint8_t)(1u << (address - 0x40u));
        if (i2c_stub.timeout_mask & bit) return XIAOTAI_ERR_TIMEOUT;
        if (i2c_stub.present_mask & bit) return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

void *fake_handle_new(void);
void fake_handle_delete(const void *handle);

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *b, uint8_t address, uint32_t hz, void **out_dev)
{
    (void)b; (void)hz;
    if (i2c_stub.add_calls < sizeof(i2c_stub.added)) {
        i2c_stub.added[i2c_stub.add_calls] = address;
    }
    ++i2c_stub.add_calls;
    *out_dev = fake_handle_new();
    *(uint8_t *)*out_dev = address;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_rm_device(xiaotai_i2c_bus_t *b, void *dev)
{
    (void)b;
    fake_handle_delete(dev);
    return fault.fail_remove ? XIAOTAI_FAIL : XIAOTAI_OK;
}

static struct {
    unsigned calls;
    int masks[8];
    float gains[8];
    int fail_mask;
} adc_gain;

static uint8_t dac_regs[256], adc_regs[256];
static bool wrong_id;
static int64_t now;
static unsigned read_count, write_count;
static bool pcm_data, last_block;

int64_t xiaotai_time_us(void) { return now; }
void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t bytes)
{
    assert(kind == XIAOTAI_MEM_INTERNAL);
    return malloc(bytes);
}
void xiaotai_mem_free(void *p) { free(p); }

int i2s_channel_read(void *channel, void *data, size_t size, size_t *done, unsigned timeout)
{
    assert(channel == fault.rx.handle && fault.rx.enabled && size >= 8 && !timeout);
    if (!pcm_data) return XIAOTAI_ERR_TIMEOUT;
    if (last_block) {
        now += 60000;
        pcm_data = last_block = false;
    }
    ++read_count;
    memcpy(data, "abcdefgh", 8);
    *done = 8;
    return 0;
}

int i2s_channel_write(void *channel, const void *data, size_t size, size_t *done, unsigned timeout)
{
    assert(channel == fault.tx.handle && fault.tx.enabled && size >= 4 && !timeout);
    if (!pcm_data) return XIAOTAI_ERR_TIMEOUT;
    assert(!memcmp(data, write_count ? "efgh" : "abcd", 4));
    ++write_count;
    *done = 4;
    return 0;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *b, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms)
{
    if (tx_size == 2) {
        assert(fault.tx.enabled);
        if (*(uint8_t *)dev >= 0x40) {
            if (*tx == 0x43) assert(!fault.rx.enabled || aw.adc_ready);
            if (*tx == 0x45 && adc_gain.fail_mask == ES7210_SEL_MIC3) return XIAOTAI_FAIL;
            if (*tx == 0x15 && tx[1] == 0) aw.adc_ready = true;
            if (*tx == 0x40 && tx[1] == 0xc0) {
                ++fault.adc_stops;
                if (fault.fail_adc_stop) return XIAOTAI_FAIL;
            }
            adc_regs[*tx] = tx[1];
        } else {
            if (*tx == 0x16 && fault.fail_gain) return XIAOTAI_FAIL;
            if (*tx == 0x0d && tx[1] == 0xfc) {
                ++fault.closes;
                if (fault.fail_close) return XIAOTAI_FAIL;
            }
            if (*tx == 0x12 && (tx[1] & 2) && fault.fail_codec_stop) return XIAOTAI_FAIL;
            dac_regs[*tx] = tx[1];
        }
        return 0;
    }
    assert(b == &bus && dev && timeout_ms > 0 && tx_size == 3);
    if (tx[0] == aw.fail_reg) return XIAOTAI_ERR_TIMEOUT;
    if (tx[0] == 4) assert((tx[2] & 3) == 3); /* constructor must not power the PA */
    else if (tx[0] == 5) assert(tx[2] & 0x10); /* nor unmute */
    else {
        assert(tx[0] == 6 && aw.muted && aw.enables && aw.adc_ready);
        aw.reg06 = (uint16_t)((tx[1] << 8) | tx[2]);
        ++aw.writes;
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *b, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    if (rx_size == 1) {
        if (*(uint8_t *)dev >= 0x40)
            *rx = *tx == 0x3d ? 0x72 : *tx == 0x3e ? 0x10 : adc_regs[*tx];
        else
            *rx = *tx == 0xfd ? (wrong_id ? 0 : 0x83) : *tx == 0xfe ? 0x11 : dac_regs[*tx];
        return 0;
    }
    assert(b == &bus && dev && timeout_ms > 0 && tx_size == 1 && *tx == 6 && rx_size == 2);
    ++aw.reads;
    rx[0] = (uint8_t)(aw.reg06 >> 8);
    rx[1] = (uint8_t)aw.reg06 ^ (aw.corrupt && aw.writes ? 1 : 0);
    return XIAOTAI_OK;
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

static int fake_codec_mute(const audio_codec_if_t *h, bool muted) { (void)h; (void)muted; return ESP_CODEC_DEV_OK; }
static int fake_codec_enable(const audio_codec_if_t *h, bool enabled)
{
    assert(h);
    if (enabled) return ESP_CODEC_DEV_OK;
    ++fault.codec_stops;
    return fault.fail_codec_stop ? ESP_CODEC_DEV_WRITE_FAIL : ESP_CODEC_DEV_OK;
}

static int fake_adc_enable(const audio_codec_if_t *h, bool enabled)
{
    assert(h);
    if (enabled) {
        /* TDM4 RX must remain disabled while ES7210 runs its enable/soft-reset sequence. */
        assert(fault.tx.enabled && !fault.rx.enabled);
        return ESP_CODEC_DEV_OK;
    }
    ++fault.adc_stops;
    return fault.fail_adc_stop ? ESP_CODEC_DEV_WRITE_FAIL : ESP_CODEC_DEV_OK;
}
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
    if (adc_gain.calls == 2) aw.adc_ready = true;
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

static int aw_mute(const audio_codec_if_t *h, bool muted)
{
    assert(h);
    if (aw.fail_mute) return ESP_CODEC_DEV_WRITE_FAIL;
    aw.muted = muted;
    if (!muted) ++aw.unmutes;
    return ESP_CODEC_DEV_OK;
}

static int aw_enable(const audio_codec_if_t *h, bool on)
{
    assert(h);
    if (on) {
        assert(aw.muted);
        ++aw.enables;
    }
    return fake_codec_enable(h, on);
}

static int aw_set_fs(const audio_codec_if_t *h, esp_codec_dev_sample_info_t *fs)
{
    assert(h && aw.muted && fs->bits_per_sample == 16 && fs->channel == 2);
    aw.rate = fs->sample_rate;
    aw.reg06 = 0x3c03;
    return ESP_CODEC_DEV_OK;
}

static int aw_vol(const audio_codec_if_t *h, float db)
{
    assert(h);
    aw.db = db;
    return ESP_CODEC_DEV_OK;
}

const audio_codec_if_t *aw88298_codec_new(aw88298_codec_cfg_t *cfg)
{
    ++aw.constructors;
    assert(cfg->hw_gain.pa_gain == 15.0f && cfg->reset_pin == -1);
    aw.ctrl = cfg->ctrl_if;
    /* Model the SDK's power-up and HMUTE=0 writes during construction. */
    uint8_t sys[] = {0x40, 0x40}, mute[] = {0, 8};
    if (aw.ctrl->write_reg(aw.ctrl, 4, 1, sys, 2) || aw.ctrl->write_reg(aw.ctrl, 5, 1, mute, 2))
        return NULL;
    audio_codec_if_t *codec = fake_codec_alloc();
    codec->mute = aw_mute;
    codec->enable = aw_enable;
    codec->set_fs = aw_set_fs;
    codec->set_vol = aw_vol;
    return codec;
}

esp_err_t i2s_channel_init_std_mode(i2s_chan_handle_t channel, const i2s_std_config_t *cfg)
{
    assert(channel);
    aw.tx = *cfg;
    return ESP_OK;
}

esp_err_t i2s_channel_init_tdm_mode(i2s_chan_handle_t channel, const i2s_tdm_config_t *cfg)
{
    assert(channel);
    fault.rx.tdm = true;
    aw.rx = *cfg;
    return ESP_OK;
}

const audio_codec_if_t *fake_es7210_new(es7210_codec_cfg_t *cfg)
{
    (void)cfg;
    audio_codec_if_t *adc = fake_codec_alloc();
    adc->enable = fake_adc_enable;
    return adc;
}

int audio_codec_delete_codec_if(const audio_codec_if_t *codec)
{
    fake_handle_delete(codec); /* SDK frees the interface even if its close failed. */
    return fault.fail_codec_delete ? ESP_CODEC_DEV_WRITE_FAIL : ESP_CODEC_DEV_OK;
}

esp_err_t i2s_new_channel(const i2s_chan_config_t *cfg, i2s_chan_handle_t *tx, i2s_chan_handle_t *rx)
{
    assert(cfg && (!!tx != !!rx));
    if (tx) assert(!fault.tx.handle && !fault.rx.handle);
    channel_t *ch = tx ? &fault.tx : &fault.rx;
    ch->tdm = false;
    assert(!ch->handle);
    *(tx ? tx : rx) = ch->handle = fake_handle_new();
    return ESP_OK;
}

static channel_t *lookup(i2s_chan_handle_t channel)
{
    assert(channel && (channel == fault.tx.handle || channel == fault.rx.handle));
    return channel == fault.tx.handle ? &fault.tx : &fault.rx;
}

esp_err_t i2s_channel_register_event_callback(i2s_chan_handle_t channel, const i2s_event_callbacks_t *events, void *ctx)
{
    channel_t *ch = lookup(channel);
    ch->on_ovf = (ch == &fault.rx) ? events->on_recv_q_ovf : events->on_send_q_ovf;
    ch->ovf_ctx = ctx;
    return ESP_OK;
}

esp_err_t i2s_channel_enable(i2s_chan_handle_t channel)
{
    channel_t *ch = lookup(channel);
    if (ch->enable_error) return ch->enable_error;
    ch->enabled = true;
    ++ch->enables;
    return ESP_OK;
}

esp_err_t i2s_channel_get_info(i2s_chan_handle_t channel, i2s_chan_info_t *info)
{
    channel_t *ch = lookup(channel);
    if (ch->info_error) return ch->info_error;
    info->is_enabled = ch->enabled;
    info->total_dma_buf_size = 4096;
    info->dir = ch == &fault.rx ? I2S_DIR_RX : I2S_DIR_TX;
    info->mode = ch->tdm ? I2S_COMM_MODE_TDM : I2S_COMM_MODE_STD;
    return ESP_OK;
}

esp_err_t i2s_channel_disable(i2s_chan_handle_t channel)
{
    channel_t *ch = lookup(channel);
    assert(ch->enabled);
    ++ch->disables;
    if (ch->disable_error) return ch->disable_error;
    ch->enabled = false;
    return ESP_OK;
}

esp_err_t i2s_del_channel(i2s_chan_handle_t channel)
{
    channel_t *ch = lookup(channel);
    ++ch->deletes;
    if (ch->enabled) return ESP_ERR_INVALID_STATE;
    if (ch->delete_error) return ch->delete_error;
    fake_handle_delete(channel);
    ch->handle = NULL;
    return ESP_OK;
}

static xiaotai_err_t amp_write(xiaotai_gpio_t *pin, uint32_t level, uint32_t timeout)
{
    assert(pin == (xiaotai_gpio_t *)&amp && amp.configs == 1 && timeout);
    ++amp.writes;
    amp.level = level;
    if (amp.gpio_error == XIAOTAI_OK) amp.applied = level;
    return amp.gpio_error;
}

static xiaotai_err_t amp_open(uint32_t pin, uint32_t mode, uint32_t initial, uint32_t timeout,
                              xiaotai_gpio_t **out)
{
    assert(pin == AMP_PIN && mode == XIAOTAI_GPIO_OUTPUT && !amp.configs);
    ++amp.configs;
    xiaotai_err_t err = amp_write((xiaotai_gpio_t *)&amp, initial, timeout);
    if (err) --amp.configs;
    else *out = (xiaotai_gpio_t *)&amp;
    return err;
}

static xiaotai_err_t board_amp(void *ctx, bool on)
{
    assert(ctx == &amp && !amp.configs);
    ++amp.writes;
    amp.level = on;
    if (amp.board_error == XIAOTAI_OK) amp.applied = on;
    return amp.board_error;
}

void xiaotai_delay_ms(uint32_t ticks)
{
    now += 1000LL * ticks;
    if (ticks == 1 || ticks == 5 || ticks == 10 || ticks == 130) return;
    if (ticks == ADC_SETTLE_MS) {
        assert(fault.tx.enabled && !fault.rx.enabled);
        ++amp.adc_settle_delays;
        return;
    }
    assert(ticks == ENABLE_MS);
    ++amp.delays;
}

static const xiaotai_audio_input_t *in;
static const xiaotai_audio_output_t *out;

static bool cancel_error;

static int test_cancel(xiaotai_job_t *job, uint32_t timeout)
{
    return cancel_error ? XIAOTAI_FAIL : bus_pcm.cancel(job, timeout);
}

static const xiaotai_chip_cap_t *test_query(uint32_t id)
{
    static const xiaotai_gpio_ops_t gpio = {.open = amp_open, .write = amp_write};
    static const xiaotai_chip_cap_t pins = {
        .struct_size = sizeof(pins), .id = XIAOTAI_CHIP_GPIO, .major = XIAOTAI_GPIO_API_VERSION_MAJOR,
        .ops = &gpio, .ops_size = sizeof(gpio),
    };
    if (id == XIAOTAI_CHIP_GPIO) return &pins;
    assert(id == XIAOTAI_CHIP_PCM);
    static xiaotai_pcm_ops_t ops;
    static xiaotai_chip_cap_t cap;
    cap = *xiaotai_chip_query(id);
    ops = bus_pcm;
    ops.cancel = test_cancel;
    cap.ops = &ops;
    return &cap;
}

static void create(int pin, bool active_low, bool use_board)
{
    memset(&amp, 0, sizeof(amp));
    const xiaotai_audio_es8311_config_t cfg = {
        .bus = &bus, .rate_hz = 16000, .group = 1, .amp_pin = pin, .amp_active_low = active_low,
        .amp = use_board ? board_amp : NULL, .amp_ctx = &amp, .amp_enable_ms = ENABLE_MS,
    };
    assert(xiaotai_audio_es8311_create(&cfg, &in, &out) == XIAOTAI_OK);
    assert(in->open(in->self) == XIAOTAI_ERR_INVALID_STATE);
    if (pin >= 0)
        assert(xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){xiaotai_chip_query, bus_route_pcm}) ==
               XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){test_query, bus_route_pcm}));
    assert(xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){test_query, bus_route_pcm}) == XIAOTAI_ERR_INVALID_STATE);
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


static void portable_codec(void)
{
    create(-1, false, true);
    wrong_id = true;
    assert(in->open(in->self) == XIAOTAI_ERR_NOT_FOUND && !handles);
    wrong_id = false;
    assert(in->open(in->self) == 0 && dac_regs[0] == 0x84);
    assert(dac_regs[0x44] == 0x58 && !(dac_regs[0x0a] & 0x40));
    assert(out->open(out->self) == 0);
    assert(out->set_volume(out->self, 70) == 0 && dac_regs[0x32] == 168);
    uint16_t buffer[8];
    size_t size;
    pcm_data = true;
    assert(!in->read(in->self, buffer, 4, &size) && size == 4);
    assert(!in->read(in->self, buffer + 2, 4, &size) && size == 4);
    assert(read_count == 1 && !memcmp(buffer, "abcdefgh", 8));
    pcm_data = false;
    cancel_error = true;
    assert(out->write(out->self, buffer, 8) == XIAOTAI_FAIL);
    cancel_error = false;
    assert(out->write(out->self, buffer, 8) == XIAOTAI_ERR_TIMEOUT);
    pcm_data = true;
    assert(!out->write(out->self, buffer, 8) && write_count == 2);
    assert(!in->read(in->self, buffer, 4, &size) && size == 4);
    assert(!in->close(in->self) && !in->open(in->self));
    assert(!in->read(in->self, buffer, 4, &size) && !memcmp(buffer, "abcd", 4));
    assert(read_count == 3);
    last_block = true;
    int64_t started = now;
    assert(in->read(in->self, buffer, 16, &size) == XIAOTAI_ERR_TIMEOUT && !size);
    assert(now - started == 1000LL * in->info.read_timeout_ms);
    memset(buffer, 0, sizeof(buffer));
    assert(in->read(in->self, buffer, 16, &size) == XIAOTAI_ERR_TIMEOUT && !size);
    assert(!in->read(in->self, buffer, 4, &size) && size == 4 && !memcmp(buffer, "efgh", 4));
    pcm_data = true;
    assert(!in->read(in->self, buffer, 16, &size) && size == 16 && !memcmp(buffer, "abcdefghabcdefgh", 16));
    pcm_data = false;
    assert(in->close(in->self) == 0);
    finish();
}

static void enable_retry(bool board, bool active_low, xiaotai_err_t gpio_error, xiaotai_err_t expected)
{
    create(board ? -1 : AMP_PIN, active_low, board);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(amp.writes == 1 && amp.level == active_low);
    amp.gpio_error = gpio_error;
    amp.board_error = board ? expected : XIAOTAI_OK;
    assert(out->set_enabled(out->self, true) == expected);
    assert(amp.writes == 2 && amp.level != active_low && !amp.delays);
    check_error(expected);

    amp.gpio_error = XIAOTAI_OK;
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
    amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
    const xiaotai_err_t expected = board ? XIAOTAI_ERR_NOT_FOUND : XIAOTAI_ERR_TIMEOUT;
    assert(out->open(out->self) == expected);
    assert(amp.writes == 1 && !amp.level && !handles);
    assert(out->set_enabled(out->self, true) == XIAOTAI_ERR_INVALID_STATE);
    xiaotai_audio_es8311_report(in, check_report, "stopped (opens 0,");
    check_error(expected);

    for (unsigned i = 0; i < 100; ++i) {
        unsigned before = amp.writes;
        amp.board_error = XIAOTAI_OK;
        amp.gpio_error = XIAOTAI_OK;
        assert(out->open(out->self) == XIAOTAI_OK);
        assert(amp.writes == before + 1 && !amp.level && handles);
        assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
        amp.board_error = XIAOTAI_ERR_NOT_FOUND;
        amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
        assert(out->close(out->self) == expected);
        assert(amp.writes == before + 3 && !amp.level && !handles);
        assert(out->set_enabled(out->self, true) == XIAOTAI_ERR_INVALID_STATE);
        check_error(expected);
    }
    amp.board_error = XIAOTAI_OK;
    amp.gpio_error = XIAOTAI_OK;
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
    amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
    assert(out->close(out->self) == XIAOTAI_ERR_TIMEOUT);
    assert(handles == active_handles && amp.writes == 3 && !amp.level);

    amp.board_error = XIAOTAI_ERR_NOT_FOUND;
    amp.gpio_error = XIAOTAI_FAIL;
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
    amp.gpio_error = XIAOTAI_OK;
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
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    const xiaotai_audio_es8311_config_t cfg = {
        .bus = &bus, .adc_address = 0x41, .rate_hz = 16000, .group = 1,
        .amp_pin = -1, .mic_gain_db = 24,
    };
    assert(xiaotai_audio_es8311_create(&cfg, &in, &out) == XIAOTAI_OK);
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){xiaotai_chip_query, bus_route_pcm}));
    assert(in->desc.channels == 4);
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
    assert(in->desc.roles[2] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[3] == XIAOTAI_CHANNEL_UNUSED);
    assert(in->open(in->self) == XIAOTAI_OK);
    /* Legacy fixed adc_address must never call probe. */
    assert(i2c_stub.probe_calls == 0u);
    assert(adc_regs[0x43] == 0x18 && adc_regs[0x44] == 0x18 && adc_regs[0x45] == 0x10);

    /* Updating mic gain adjusts MIC1|MIC2 only, keeping MIC3 reference at 0 dB. */
    assert(in->set_gain_db(in->self, 18) == XIAOTAI_OK);
    assert(adc_regs[0x43] == 0x16 && adc_regs[0x44] == 0x16 && adc_regs[0x45] == 0x10);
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

static void es7210_probe_list_validation(void)
{
    const xiaotai_audio_input_t *tmp_in = NULL;
    const xiaotai_audio_output_t *tmp_out = NULL;
    xiaotai_audio_es8311_config_t cfg = {
        .bus = &bus, .rate_hz = 16000, .group = 1, .amp_pin = -1, .mic_gain_db = 24,
        .adc_addresses = {0x40, 0x41, 0x42, 0x43}, .adc_address_count = 4,
        .mic_slot = 2, .reference_slot = 1,
    };

    /* Count > 4 rejected. */
    cfg.adc_address_count = 5;
    assert(xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out) == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_address_count = 4;

    /* Mixing legacy fixed adc_address with probe list rejected. */
    cfg.adc_address = 0x41;
    assert(xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out) == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_address = 0;

    /* Address outside 0x40..0x43 rejected. */
    cfg.adc_addresses[3] = 0x44;
    assert(xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out) == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_addresses[3] = 0x3f;
    assert(xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out) == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_addresses[3] = 0x43;

    /* Duplicate probe addresses rejected. */
    cfg.adc_addresses[2] = 0x40;
    assert(xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out) == XIAOTAI_ERR_INVALID_ARG);
    cfg.adc_addresses[2] = 0x42;

    /* Duplicate or out-of-range TDM4 slots rejected. */
    cfg.mic_slot = 1;
    cfg.reference_slot = 1;
    assert(xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out) == XIAOTAI_ERR_INVALID_ARG);
    cfg.mic_slot = 4;
    assert(xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out) == XIAOTAI_ERR_INVALID_ARG);
    cfg.mic_slot = 2;
    cfg.reference_slot = 4;
    assert(xiaotai_audio_es8311_create(&cfg, &tmp_in, &tmp_out) == XIAOTAI_ERR_INVALID_ARG);

    /* Count 0 ignores probe list and slot fields (ES8311 full duplex zero-init regression). */
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    cfg.adc_address_count = 0;
    cfg.adc_addresses[0] = 0x99;
    cfg.mic_slot = 9;
    cfg.reference_slot = 9;
    assert(xiaotai_audio_es8311_create(&cfg, &in, &out) == XIAOTAI_OK);
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){xiaotai_chip_query, bus_route_pcm}));
    assert(in->desc.channels == 2);
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC && in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(i2c_stub.probe_calls == 0u);
    assert(in->close(in->self) == XIAOTAI_OK);
    assert(!handles);
    free(part);
    part = NULL;
}

static void es7210_probe_and_tdm4_slots(void)
{
    /* Waveshare P4 4.3C layout: ES8311@0x18 + ES7210 probed on 0x40..0x43,
     * TDM4 physical slot 2 = MIC2 (mic), physical slot 1 = MIC3 (0 dB reference). */
    memset(&amp, 0, sizeof(amp));
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    const xiaotai_audio_es8311_config_t p4_cfg = {
        .bus = &bus, .address = 0x18, .rate_hz = 16000, .group = 1,
        .amp_pin = -1, .mic_gain_db = 24,
        .adc_addresses = {0x40, 0x41, 0x42, 0x43}, .adc_address_count = 4,
        .mic_slot = 2, .reference_slot = 1,
    };
    assert(xiaotai_audio_es8311_create(&p4_cfg, &in, &out) == XIAOTAI_OK);
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){xiaotai_chip_query, bus_route_pcm}));
    /* create() does not touch the I2C bus. */
    assert(i2c_stub.probe_calls == 0u && i2c_stub.add_calls == 0u);
    assert(in->desc.channels == 4);
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_UNUSED);
    assert(in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
    assert(in->desc.roles[2] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[3] == XIAOTAI_CHANNEL_UNUSED);

    /* ES7210 answers at 0x42 -> probes 0x40, 0x41, 0x42 in order and stops. */
    memset(&fault, 0, sizeof(fault));
    i2c_stub.present_mask = (uint8_t)(1u << (0x42u - 0x40u));
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(amp.adc_settle_delays == 1u && fault.tx.enabled && fault.rx.enabled);
    assert(fault.tx.enables == 1u && fault.rx.enables == 1u && fault.rx.disables == 0u);
    assert(i2c_stub.probe_calls == 3u);
    assert(i2c_stub.probed[0] == 0x40u && i2c_stub.probed[1] == 0x41u && i2c_stub.probed[2] == 0x42u);
    assert(i2c_stub.add_calls == 2u && i2c_stub.added[0] == 0x18u && i2c_stub.added[1] == 0x42u);
    xiaotai_audio_es8311_report(in, check_report, "+ es7210 at 0x42");

    /* Simulate startup RX DMA overflows during PA/camera init before first read:
     * first read must cycle RX alone once (leaving TX continuous), second read must not. */
    assert(fault.rx.on_ovf != NULL);
    for (unsigned i = 0; i < 5u; ++i) (void)fault.rx.on_ovf(fault.rx.handle, NULL, fault.rx.ovf_ctx);
    int16_t tdm_frame[4];
    size_t got = 0;
    assert(in->read(in->self, tdm_frame, sizeof(tdm_frame), &got) == XIAOTAI_ERR_TIMEOUT);
    assert(fault.rx.disables == 1u && fault.rx.enables == 2u && fault.tx.disables == 0u && fault.tx.enables == 1u);
    assert(in->read(in->self, tdm_frame, sizeof(tdm_frame), &got) == XIAOTAI_ERR_TIMEOUT);
    assert(fault.rx.disables == 1u && fault.rx.enables == 2u);

    /* MIC2 gets mic_gain_db (24 dB); MIC3 reference gets 0 dB to prevent clipping. */
    assert(adc_regs[0x44] == 0x18 && adc_regs[0x45] == 0x10);

    /* Runtime gain update touches MIC2 only, leaving MIC3 reference at 0 dB. */
    assert(in->set_gain_db(in->self, 15) == XIAOTAI_OK);
    assert(adc_regs[0x44] == 0x15 && adc_regs[0x45] == 0x10);

    /* Closing cleans all handles and clears resolved address in report. */
    assert(in->close(in->self) == XIAOTAI_OK);
    assert(!handles);
    xiaotai_audio_es8311_report(in, check_report, "+ es7210 (probe)");

    /* Opening output first starts the shared TDM4 RX channel; overflows that
     * occur before input->open() must still trigger the single RX reset on the
     * first input->read(). */
    memset(&fault, 0, sizeof(fault));
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    i2c_stub.present_mask = (uint8_t)(1u << (0x42u - 0x40u));
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(fault.tx.enabled && fault.rx.enabled && fault.rx.enables == 1u && fault.rx.disables == 0u);
    assert(fault.rx.on_ovf != NULL);
    for (unsigned i = 0; i < 3u; ++i) (void)fault.rx.on_ovf(fault.rx.handle, NULL, fault.rx.ovf_ctx);
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(in->read(in->self, tdm_frame, sizeof(tdm_frame), &got) == XIAOTAI_ERR_TIMEOUT);
    assert(fault.rx.disables == 1u && fault.rx.enables == 2u && fault.tx.disables == 0u && fault.tx.enables == 1u);
    assert(in->read(in->self, tdm_frame, sizeof(tdm_frame), &got) == XIAOTAI_ERR_TIMEOUT);
    assert(fault.rx.disables == 1u && fault.rx.enables == 2u);
    assert(in->close(in->self) == XIAOTAI_OK);
    assert(out->close(out->self) == XIAOTAI_OK);
    assert(!handles);

    /* None of 0x40..0x43 responds -> NOT_FOUND and full rollback. */
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    assert(in->open(in->self) == XIAOTAI_ERR_NOT_FOUND);
    assert(i2c_stub.probe_calls == 4u && !handles);
    check_error(XIAOTAI_ERR_NOT_FOUND);

    /* Probe timeout without any ACK -> TIMEOUT and full rollback. */
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    i2c_stub.timeout_mask = 1u << 1; /* 0x41 times out */
    assert(in->open(in->self) == XIAOTAI_ERR_TIMEOUT);
    assert(!handles);

    /* Retry succeeds once 0x40 responds. */
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    i2c_stub.present_mask = 1u << 0; /* 0x40 */
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(i2c_stub.probe_calls == 1u && i2c_stub.probed[0] == 0x40u);
    assert(in->close(in->self) == XIAOTAI_OK);
    assert(!handles);
    free(part);
    part = NULL;

    /* Custom order {0x43, 0x41, 0x40} + slot 0 (MIC1) / slot 3 (MIC4) verify slot 0 is valid. */
    memset(&adc_gain, 0, sizeof(adc_gain));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    const xiaotai_audio_es8311_config_t custom_cfg = {
        .bus = &bus, .address = 0x18, .rate_hz = 16000, .group = 1,
        .amp_pin = -1, .mic_gain_db = 12,
        .adc_addresses = {0x43, 0x41, 0x40, 0}, .adc_address_count = 3,
        .mic_slot = 0, .reference_slot = 3,
    };
    assert(xiaotai_audio_es8311_create(&custom_cfg, &in, &out) == XIAOTAI_OK);
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){xiaotai_chip_query, bus_route_pcm}));
    assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC);
    assert(in->desc.roles[1] == XIAOTAI_CHANNEL_UNUSED);
    assert(in->desc.roles[2] == XIAOTAI_CHANNEL_UNUSED);
    assert(in->desc.roles[3] == XIAOTAI_CHANNEL_REFERENCE);

    /* Both 0x41 and 0x40 present: supplied order picks 0x41 after probing 0x43. */
    i2c_stub.present_mask = (1u << 1) | (1u << 0);
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(i2c_stub.probe_calls == 2u && i2c_stub.probed[0] == 0x43u && i2c_stub.probed[1] == 0x41u);
    assert(i2c_stub.added[1] == 0x41u);
    assert(adc_regs[0x43] == 0x14 && adc_regs[0x46] == 0x10);
    assert(in->close(in->self) == XIAOTAI_OK);
    assert(!handles);
    free(part);
    part = NULL;
}

static xiaotai_audio_aw88298_config_t speaker_config(void)
{
    return (xiaotai_audio_aw88298_config_t){
        .bus = &bus, .rate_hz = 16000, .group = 2, .amp_gain_db = 15, .mic_gain_db = 30,
        .adc_addresses = {0x42, 0x40}, .adc_address_count = 2, .mic_slot = 0, .reference_slot = 1,
    };
}

static void invalid_aw(xiaotai_audio_aw88298_config_t cfg)
{
    const xiaotai_audio_input_t mic = {0}, *input = &mic;
    const xiaotai_audio_output_t speaker = {0}, *output = &speaker;
    assert(xiaotai_audio_aw88298_create(&cfg, &input, &output) == XIAOTAI_ERR_INVALID_ARG);
    assert(input == &mic && output == &speaker && !part);
}

static void reset_aw(void)
{
    memset(&aw, 0, sizeof(aw));
    memset(&i2c_stub, 0, sizeof(i2c_stub));
    memset(&adc_gain, 0, sizeof(adc_gain));
    i2c_stub.present_mask = 1;
}

static void aw_pair(void)
{
    reset_aw();
    xiaotai_audio_aw88298_config_t c = speaker_config();
    c.adc_address_count = 0;
    invalid_aw(c);
    c.adc_address_count = 5;
    invalid_aw(c);
    c.adc_address_count = 2;
    c.adc_addresses[0] = 0x40;
    invalid_aw(c);
    c.adc_addresses[0] = 0x44;
    invalid_aw(c);
    c = speaker_config();
    c.address = 0x80;
    invalid_aw(c);
    c.address = 0x40;
    invalid_aw(c);
    c = speaker_config();
    c.mic_slot = 1;
    invalid_aw(c);
    c.mic_slot = 4;
    invalid_aw(c);
    c = speaker_config();
    c.amp_gain_db = 31;
    invalid_aw(c);
    c = speaker_config();
    c.rate_hz = 0;
    invalid_aw(c);
    assert(!i2c_stub.probe_calls && !i2c_stub.add_calls);

    for (int rate = 8000; rate <= 16000; rate *= 2) {
        c = speaker_config();
        c.rate_hz = (uint32_t)rate;
        reset_aw();
        assert(xiaotai_audio_aw88298_create(&c, &in, &out) == XIAOTAI_OK);
        assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){xiaotai_chip_query, bus_route_pcm}));
        c.adc_addresses[1] = 0x43;
        assert(!i2c_stub.add_calls && !i2c_stub.probe_calls && !handles);
        assert(in->info.group == 2 && out->info.group == 2 && in->desc.channels == 4 && out->desc.channels == 2);
        assert(in->desc.roles[0] == XIAOTAI_CHANNEL_MIC && in->desc.roles[1] == XIAOTAI_CHANNEL_REFERENCE);
        assert(in->desc.roles[2] == XIAOTAI_CHANNEL_UNUSED && in->desc.roles[3] == XIAOTAI_CHANNEL_UNUSED);
        for (int i = 0; i < 100; ++i) {
            reset_aw();
            if (i % 2) assert(out->open(out->self) == XIAOTAI_OK);
            assert(in->open(in->self) == XIAOTAI_OK && aw.muted && !aw.unmutes);
            assert(out->open(out->self) == XIAOTAI_OK && aw.constructors == 1);
            assert(aw.rate == rate && aw.reg06 == 0x3c23 && aw.reads == 2 && aw.writes == 1);
            assert(aw.tx.slot_cfg.slot_bit_width == 32 && aw.tx.slot_cfg.ws_width == 32);
            assert(aw.rx.slot_cfg.slot_bit_width == 16 && aw.rx.slot_cfg.total_slot == 4);
            assert(i2c_stub.added[0] == 0x36 && i2c_stub.added[1] == 0x40);
            assert(i2c_stub.probed[0] == 0x42 && i2c_stub.probed[1] == 0x40);
            if (rate == 16000) {
                assert(adc_regs[0x43] == 0x1a && adc_regs[0x45] == 0x10 && !adc_gain.calls);
            } else {
                assert(adc_gain.masks[0] == ES7210_SEL_MIC1 && adc_gain.gains[0] == 30);
                assert(adc_gain.masks[1] == ES7210_SEL_MIC3 && adc_gain.gains[1] == 0);
            }
            xiaotai_audio_aw88298_report(in, check_report, "aw88298 at 0x36 + es7210 at 0x40");
            assert(out->set_volume(out->self, 70) == XIAOTAI_OK && aw.db == -15.0f);
            assert(out->set_muted(out->self, false) == XIAOTAI_OK && aw.muted && !aw.unmutes);
            assert(out->set_enabled(out->self, true) == XIAOTAI_OK && !aw.muted);
            assert(out->set_muted(out->self, true) == XIAOTAI_OK && aw.muted);
            assert(out->set_enabled(out->self, false) == XIAOTAI_OK);
            assert(out->set_enabled(out->self, true) == XIAOTAI_OK && aw.muted);
            aw.fail_mute = true;
            assert(out->set_muted(out->self, false) != XIAOTAI_OK && aw.muted);
            aw.fail_mute = false;
            assert(out->set_muted(out->self, false) == XIAOTAI_OK && !aw.muted);
            if (!i) {
                aw.fail_mute = true;
                assert(out->close(out->self) != XIAOTAI_OK && handles);
                assert(out->open(out->self) != XIAOTAI_OK);
                aw.fail_mute = false;
                assert(out->open(out->self) == XIAOTAI_OK && aw.muted);
            }
            assert(out->close(out->self) == XIAOTAI_OK && aw.muted && handles);
            assert(out->set_muted(out->self, false) == XIAOTAI_ERR_INVALID_STATE && aw.muted);
            assert(in->close(in->self) == XIAOTAI_OK && !handles);
        }
        reset_aw();
        aw.corrupt = true;
        assert(out->open(out->self) != XIAOTAI_OK && !handles && !aw.unmutes);
        reset_aw();
        aw.fail_reg = 6;
        assert(in->open(in->self) != XIAOTAI_OK && !handles && !aw.unmutes);
        reset_aw();
        aw.fail_reg = 5;
        assert(in->open(in->self) != XIAOTAI_OK && !handles && !aw.unmutes);
        reset_aw();
        adc_gain.fail_mask = ES7210_SEL_MIC3;
        assert(in->open(in->self) != XIAOTAI_OK && !handles && !aw.unmutes);
        reset_aw();
        i2c_stub.present_mask = 0;
        assert(in->open(in->self) == XIAOTAI_ERR_NOT_FOUND && !handles && !aw.unmutes);
        reset_aw();
        assert(out->open(out->self) == XIAOTAI_OK && aw.muted);
        fault.fail_codec_delete = true;
        assert(out->close(out->self) == XIAOTAI_FAIL && !handles);
        fault.fail_codec_delete = false;
        finish();
    }
}

static void capture_amp_retry(bool board)
{
    memset(&fault, 0, sizeof(fault));
    create(board ? -1 : AMP_PIN, false, board);
    assert(in->close(in->self) == XIAOTAI_OK && !amp.configs && !amp.writes);
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK && amp.applied);

    amp.board_error = XIAOTAI_ERR_TIMEOUT;
    amp.gpio_error = XIAOTAI_ERR_TIMEOUT;
    assert(out->close(out->self) == XIAOTAI_ERR_TIMEOUT && handles && amp.writes == 3);
    assert(in->close(in->self) == XIAOTAI_ERR_TIMEOUT && !handles && amp.writes == 4);
    assert(in->close(in->self) == XIAOTAI_ERR_TIMEOUT && amp.writes == 5);
    assert(!amp.level && amp.applied);
    check_error(XIAOTAI_ERR_TIMEOUT);

    amp.board_error = XIAOTAI_OK;
    amp.gpio_error = XIAOTAI_OK;
    assert(in->close(in->self) == XIAOTAI_OK && amp.writes == 6 && !amp.applied);
    assert(in->close(in->self) == XIAOTAI_OK && amp.writes == 6);
    assert(fault.closes == 1 && fault.rx.deletes == 1 && fault.tx.deletes == 1);
    finish();
}

static void aw_capture_amp_retry(bool fail_stop)
{
    memset(&fault, 0, sizeof(fault));
    reset_aw();
    const xiaotai_audio_aw88298_config_t c = speaker_config();
    assert(xiaotai_audio_aw88298_create(&c, &in, &out) == XIAOTAI_OK);
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){xiaotai_chip_query, bus_route_pcm}));
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK && !aw.muted);
    aw.fail_mute = true;
    fault.fail_codec_stop = fail_stop;
    assert(out->close(out->self) == XIAOTAI_FAIL && !fault.codec_stops);
    assert(in->close(in->self) == XIAOTAI_FAIL && !aw.muted);
    assert(fault.codec_stops == 1 && (handles != 0) == fail_stop);

    /* Only a failed hard stop leaves a live codec to mute on retry. */
    aw.fail_mute = fault.fail_codec_stop = false;
    assert(in->close(in->self) == XIAOTAI_OK && !handles && aw.muted == fail_stop);
    assert(fault.codec_stops == (fail_stop ? 2u : 1u) && fault.adc_stops == 1);
    assert(fault.rx.deletes == 1 && fault.tx.deletes == 1);
    finish();
}

static void device_close_retry(void)
{
    memset(&fault, 0, sizeof(fault));
    create(-1, false, true);
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    fault.fail_close = true;
    assert(out->close(out->self) == XIAOTAI_OK && !amp.level && !fault.closes);
    const unsigned live = handles;
    assert(in->close(in->self) == XIAOTAI_FAIL);
    assert(fault.closes == 1 && handles == live);
    check_error(XIAOTAI_FAIL);
    xiaotai_audio_es8311_report(in, check_report, "cleanup pending");
    assert(out->set_volume(out->self, 50) == XIAOTAI_ERR_INVALID_STATE);
    assert(out->open(out->self) == XIAOTAI_FAIL && fault.closes == 2 && handles == live);
    fault.fail_close = false;
    fault.fail_remove = true;
    const unsigned before = audio_errors;
    assert(in->close(in->self) == XIAOTAI_OK && !handles && fault.closes == 3);
    assert(audio_errors > before);
    fault.fail_remove = false;
    assert(fault.tx.disables == 1 && fault.rx.disables == 1);
    assert(out->open(out->self) == XIAOTAI_OK);
    fault.fail_codec_stop = true;
    assert(out->close(out->self) == XIAOTAI_FAIL && fault.closes == 3 && handles == live);
    fault.fail_codec_stop = false;
    assert(out->close(out->self) == XIAOTAI_OK && !handles);
    finish();
}

static void channel_retry(void)
{
    memset(&fault, 0, sizeof(fault));
    create(-1, false, true);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(in->open(in->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(in->close(in->self) == XIAOTAI_OK && amp.level && !fault.closes);
    fault.tx.disable_error = ESP_ERR_TIMEOUT;
    fault.rx.delete_error = ESP_ERR_NO_MEM;
    /* The RX slave is released first, so its error takes precedence. */
    assert(out->close(out->self) == XIAOTAI_ERR_NO_MEM && !amp.level);
    check_error(XIAOTAI_ERR_NO_MEM);
    assert(handles == 2 && fault.tx.enabled && !fault.tx.deletes && fault.rx.deletes == 1);
    fault.tx.disable_error = ESP_OK;
    assert(in->open(in->self) == XIAOTAI_ERR_NO_MEM && handles == 1 && !fault.tx.handle);
    assert(fault.closes == 1 && fault.tx.disables == 2 && fault.rx.disables == 1);
    fault.rx.delete_error = ESP_OK;
    assert(in->open(in->self) == XIAOTAI_OK && fault.tx.deletes == 1 && fault.rx.deletes == 3);
    fault.tx.disable_error = ESP_ERR_TIMEOUT;
    assert(in->close(in->self) == XIAOTAI_ERR_TIMEOUT && handles == 1);
    assert(fault.tx.deletes == 1 && !fault.rx.handle);
    fault.tx.disable_error = ESP_OK;
    assert(in->close(in->self) == XIAOTAI_OK && !handles && fault.tx.disables == 4);

    assert(out->open(out->self) == XIAOTAI_OK);
    amp.board_error = XIAOTAI_ERR_NOT_FOUND;
    fault.tx.delete_error = ESP_ERR_TIMEOUT;
    assert(out->close(out->self) == XIAOTAI_ERR_NOT_FOUND && handles == 1);
    check_error(XIAOTAI_ERR_NOT_FOUND);
    amp.board_error = XIAOTAI_OK;
    assert(out->close(out->self) == XIAOTAI_ERR_TIMEOUT && handles == 1);
    fault.tx.delete_error = ESP_OK;
    finish();
}

static void failed_start_retry(void)
{
    memset(&fault, 0, sizeof(fault));
    create(-1, false, true);
    fault.tx.info_error = ESP_ERR_TIMEOUT;
    assert(out->open(out->self) == XIAOTAI_ERR_TIMEOUT && !handles);
    fault.tx.info_error = ESP_OK;
    fault.rx.enable_error = ESP_ERR_NO_MEM;
    fault.tx.disable_error = ESP_ERR_TIMEOUT;
    assert(out->open(out->self) == XIAOTAI_ERR_NO_MEM && !amp.level);
    check_error(XIAOTAI_ERR_NO_MEM);
    assert(!fault.rx.disables && !fault.rx.handle && handles == 1);
    fault.rx.enable_error = ESP_OK;
    assert(out->open(out->self) == XIAOTAI_ERR_TIMEOUT && handles == 1);
    fault.tx.disable_error = ESP_OK;
    fault.fail_gain = fault.fail_close = true;
    assert(in->open(in->self) == XIAOTAI_FAIL && fault.closes == 2 && handles);
    fault.fail_gain = fault.fail_close = false;
    assert(in->open(in->self) == XIAOTAI_OK && fault.closes == 3);
    assert(in->close(in->self) == XIAOTAI_OK && !handles);
    finish();
}

static void direct_close_retry(void)
{
    memset(&fault, 0, sizeof(fault));
    reset_aw();
    const xiaotai_audio_aw88298_config_t c = speaker_config();
    assert(xiaotai_audio_aw88298_create(&c, &in, &out) == XIAOTAI_OK);
    assert(!xiaotai_audio_bind_pcm(in, (audio_pcm_binding_t){xiaotai_chip_query, bus_route_pcm}));
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK && !aw.muted);
    fault.fail_adc_stop = true;
    assert(out->close(out->self) == XIAOTAI_FAIL && aw.muted && handles);
    assert(fault.adc_stops == 1 && fault.codec_stops == 1);
    fault.fail_adc_stop = false;
    fault.rx.disable_error = ESP_ERR_TIMEOUT;
    assert(out->close(out->self) == XIAOTAI_ERR_TIMEOUT);
    assert(fault.adc_stops == 2 && fault.codec_stops == 1 && !fault.rx.deletes);
    fault.rx.disable_error = ESP_OK;
    assert(out->close(out->self) == XIAOTAI_OK && !handles);
    assert(fault.tx.disables == 1 && fault.tx.deletes == 1 && fault.rx.deletes == 1);

    reset_aw();
    adc_gain.fail_mask = ES7210_SEL_MIC3;
    fault.fail_codec_stop = true;
    assert(in->open(in->self) == XIAOTAI_FAIL && handles && aw.muted);
    assert(in->close(in->self) == XIAOTAI_FAIL && fault.adc_stops == 4);
    fault.fail_codec_stop = false;
    memset(&adc_gain, 0, sizeof(adc_gain));
    assert(in->open(in->self) == XIAOTAI_OK && aw.muted);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK && !aw.muted);
    aw.fail_mute = true;
    assert(out->close(out->self) == XIAOTAI_FAIL && !aw.muted && handles);
    aw.fail_mute = false;
    assert(in->close(in->self) == XIAOTAI_OK && aw.muted && !handles);
    finish();
}

int main(void)
{
    portable_codec();
    capture_amp_retry(true);
    capture_amp_retry(false);
    aw_capture_amp_retry(true);
    aw_capture_amp_retry(false);
    device_close_retry();
    channel_retry();
    failed_start_retry();
    direct_close_retry();
    aw_pair();
    enable_retry(false, false, XIAOTAI_FAIL, XIAOTAI_FAIL);
    enable_retry(false, true, XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_TIMEOUT);
    enable_retry(true, false, XIAOTAI_OK, XIAOTAI_ERR_NOT_FOUND);
    enable_retry(true, false, XIAOTAI_OK, XIAOTAI_ERR_TIMEOUT);
    disable_retry(false);
    disable_retry(true);
    failed_open_and_close(true);
    failed_open_and_close(false);
    close_while_capturing(true);
    close_while_capturing(false);
    es7210_reference_gain();
    es7210_probe_list_validation();
    es7210_probe_and_tdm4_slots();

    create(-1, false, false);
    assert(out->open(out->self) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(out->set_enabled(out->self, true) == XIAOTAI_OK);
    assert(!amp.writes && !amp.delays);
    finish();
    return 0;
}
