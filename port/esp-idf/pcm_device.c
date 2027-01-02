// SPDX-License-Identifier: MIT
#include "pcm_device.h"
#include "fpu_runner.h"
#if defined(PCM_HAS_ADC) || defined(PCM_HAS_AMP)
#include "esp_codec_dev_defaults.h"
#ifdef PCM_HAS_ADC
#include "es7210_adc.h"
#endif
#include <string.h>

typedef struct {
    audio_codec_ctrl_if_t ctrl;
    const xiaotai_pcm_device_t *device;
    const audio_codec_if_t *codec;
    int error;
    bool gated, stop, muted;
} device_t;
static device_t amp, adc;

/* The borrowed route already enforces the selected speed and serialization.
 * Latch the first transfer failure even when the codec combines return codes. */
static int transfer(device_t *d, const uint8_t *tx, uint32_t bytes, uint8_t *rx, uint32_t count)
{
    const xiaotai_pcm_device_t *c = d->device;
    const uint32_t ms = pcm_transfer_timeout();
    if (!d->error && !ms) d->error = XIAOTAI_ERR_TIMEOUT;
    if (!d->error) d->error = c->i2c->transfer(c->bus, c->address, tx, bytes, rx, count, ms);
    return d->error ? (count ? ESP_CODEC_DEV_READ_FAIL : ESP_CODEC_DEV_WRITE_FAIL) : ESP_CODEC_DEV_OK;
}

static int read_reg(const audio_codec_ctrl_if_t *ctrl, int reg, int n, void *data, int len)
{
    if (!data || len <= 0 || (n != 1 && n != 2)) return ESP_CODEC_DEV_INVALID_ARG;
    const uint8_t addr[] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    return transfer((device_t *)ctrl, addr + 2 - n, n, data, len);
}

static int write_reg(const audio_codec_ctrl_if_t *ctrl, int reg, int n, void *data, int len)
{
    if ((n != 1 && n != 2) || len < 0 || (len && !data)) return ESP_CODEC_DEV_INVALID_ARG;
    uint8_t bytes[16];
    if (len > (int)sizeof(bytes) - n) return ESP_CODEC_DEV_NOT_SUPPORT;
    device_t *d = (device_t *)ctrl;
    if (n == 2) bytes[0] = (uint8_t)(reg >> 8);
    bytes[n - 1] = (uint8_t)reg;
    if (len) memcpy(bytes + n, data, len);
    /* Constructor writes PWDN=0 and HMUTE=0 before returning its handle. */
    if (d->gated && n == 1 && len == 2) {
        if (reg == 4) bytes[2] |= 3;
        if (reg == 5) bytes[2] |= 0x10;
    }
    return transfer(d, bytes, n + len, NULL, 0);
}

static bool is_open(const audio_codec_ctrl_if_t *ctrl)
{
    return ((const device_t *)ctrl)->device != NULL;
}

static int get_info(const audio_codec_ctrl_if_t *ctrl, audio_codec_ctrl_info_t *info)
{
    const xiaotai_pcm_device_t *d = ((const device_t *)ctrl)->device;
    if (!info || !d) return ESP_CODEC_DEV_INVALID_ARG;
    info->type = AUDIO_CODEC_CTRL_I2C;
    info->i2c.addr = d->address << 1;
    info->i2c.port = d->controller;
    return ESP_CODEC_DEV_OK;
}

static int result(device_t *d, int code)
{
    int err = d->error;
    d->error = 0;
    if (err) return err;
    if (!code || code == ESP_CODEC_DEV_NO_MEM || code == ESP_CODEC_DEV_INVALID_ARG ||
        code == ESP_CODEC_DEV_NOT_SUPPORT || code == ESP_CODEC_DEV_WRONG_STATE) return code;
    return XIAOTAI_FAIL;
}

#ifdef PCM_HAS_ADC
static int inputs(uint32_t mask)
{
    const int map[] = {ES7210_SEL_MIC1, ES7210_SEL_MIC3, ES7210_SEL_MIC2, ES7210_SEL_MIC4};
    int selected = 0;
    for (unsigned i = 0; i < 4; ++i) if (mask & (1U << i)) selected |= map[i];
    return selected;
}

static int gain(uint32_t slots, int db)
{
    return result(&adc, adc.codec->set_mic_channel_gain(adc.codec, inputs(slots), (float)db));
}
#endif

#ifdef PCM_HAS_AMP
/* Integer-only fast path. Keep the original in-place mute on targets
 * without isolation, where outlining this adds code even at -Os. */
static inline __attribute__((always_inline)) int mute_amp(int value)
{
    int err = result(&amp, amp.codec->mute(amp.codec, value != 0));
    amp.muted = !err && value;
    return err;
}
#endif

#if XT_S3_FPU_ISOLATE
typedef struct {
    uint32_t role;
    int value;
} control_args_t;

static __attribute__((noinline)) int pcm_control_worker(void *arg)
{
    const control_args_t *control = arg;
    uint32_t role = control->role;
    int value = control->value;
#else
int pcm_hw_control(uint32_t role, int value)
{
#endif
#ifdef PCM_HAS_ADC
    if (role == PCM_ADC) return gain(pcm_config->mic_mask, value);
#endif
#ifdef PCM_HAS_AMP
    if (role == XIAOTAI_PCM_VOLUME) return result(&amp, amp.codec->set_vol(amp.codec, value * 0.5f));
#if !XT_S3_FPU_ISOLATE
    if (role == PCM_AMP) return mute_amp(value);
#endif
#endif
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

#if XT_S3_FPU_ISOLATE
int pcm_hw_control(uint32_t role, int value)
{
#ifdef PCM_HAS_AMP
    if (role == PCM_AMP) return mute_amp(value);
#endif
    control_args_t control = {role, value};
    return xt_fpu_run(pcm_control_worker, &control);
}
#endif

/* Construction and teardown already run on the isolated task. */
static inline int mute_output(void)
{
#if !XT_S3_FPU_ISOLATE
    return pcm_hw_control(PCM_AMP, 1);
#elif defined(PCM_HAS_AMP)
    return mute_amp(1);
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

#if XT_S3_FPU_ISOLATE
static __attribute__((noinline)) int pcm_start_worker(void *arg)
{
    const xiaotai_pcm_device_t *device = arg;
#else
int pcm_hw_start(const xiaotai_pcm_device_t *device)
{
#endif
    const bool output = device->role == PCM_AMP;
    device_t *d = output ? &amp : &adc;
    if (device->controller > UINT8_MAX) return XIAOTAI_ERR_NOT_FOUND;
    *d = (device_t){
        .device = device, .gated = output,
        .ctrl = {.read_reg = read_reg, .write_reg = write_reg, .is_open = is_open, .get_info = get_info},
    };
#ifdef PCM_HAS_AMP
    if (output) {
        aw88298_codec_cfg_t cfg = {
            .ctrl_if = &d->ctrl, .reset_pin = -1,
            /* Digital input: a unity ratio prevents the SDK's default
             * 3.3/5 V analog stage from biasing the fixed compensation. */
            .hw_gain = {.pa_gain = (float)device->gain_db, .pa_voltage = 1, .codec_dac_voltage = 1},
        };
        d->codec = aw88298_codec_new(&cfg);
    }
#endif
#ifdef PCM_HAS_ADC
    if (!output) {
        es7210_codec_cfg_t cfg = {
            .ctrl_if = &d->ctrl, .mic_selected = inputs(15), .mclk_src = ES7210_MCLK_FROM_PAD,
            .mclk_div = pcm_config->mclk_multiple,
        };
        d->codec = es7210_codec_new(&cfg);
    }
#endif
    int err = result(d, d->codec ? 0 : XIAOTAI_ERR_NO_MEM);
    if (err) return err;
    if (output) {
        err = mute_output();
        if (err) return err;
        d->gated = false;
    }
    esp_codec_dev_sample_info_t fs = {
        .bits_per_sample = 16, .channel = output ? 2 : 4, .sample_rate = pcm_config->rate_hz,
        .mclk_multiple = pcm_config->mclk_multiple,
    };
    err = result(d, d->codec->set_fs(d->codec, &fs));
    if (!err) {
        d->stop = true;
        err = result(d, d->codec->enable(d->codec, true));
    }
#ifdef PCM_HAS_ADC
    if (!err && !output) err = gain(pcm_config->mic_mask, device->gain_db);
    if (!err && !output) err = gain(pcm_config->reference_mask, 0);
#endif
    return err;
}

#if XT_S3_FPU_ISOLATE
int pcm_hw_start(const xiaotai_pcm_device_t *device)
{
    return xt_fpu_run(pcm_start_worker, (void *)device);
}
#endif

int pcm_device_clock(void)
{
    if (!amp.codec) return 0;
    uint8_t value[2], actual[2];
    int err = result(&amp, read_reg(&amp.ctrl, 6, 1, value, 2));
    if (err) return err;
    value[1] = (uint8_t)((value[1] & ~0x30U) | 0x20U);
    err = result(&amp, write_reg(&amp.ctrl, 6, 1, value, 2));
    if (!err) err = result(&amp, read_reg(&amp.ctrl, 6, 1, actual, 2));
    if (err) return err;
    return memcmp(value, actual, 2) ? XIAOTAI_ERR_INVALID_RESPONSE : 0;
}

static int stop(device_t *d)
{
    if (!d->stop) return 0;
    int err = result(d, d->codec->enable(d->codec, false));
    if (!err) d->stop = false;
    return err;
}

static int destroy(device_t *d)
{
    int err = d->codec ? result(d, audio_codec_delete_codec_if(d->codec)) : 0;
    /* The SDK frees the interface even when its close method fails. */
    *d = (device_t){0};
    return err;
}

int pcm_device_stop(void)
{
    /* A failed mute needs the live amp and clock for retry, not the ADC. */
    int mute_err = amp.stop && !amp.muted ? mute_output() : 0;
    int adc_err = stop(&adc);
    int amp_err = mute_err ? 0 : stop(&amp);
    int adc_delete = adc.stop ? 0 : destroy(&adc);
    int amp_delete = amp.stop ? 0 : destroy(&amp);
    if (mute_err) return mute_err;
    if (adc_err) return adc_err;
    if (amp_err) return amp_err;
    return adc_delete ? adc_delete : amp_delete;
}
#else
int pcm_hw_control(uint32_t role, int value)
{
    (void)role;
    (void)value;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
int pcm_hw_start(const xiaotai_pcm_device_t *device)
{
    (void)device;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
int pcm_device_clock(void) { return 0; }
int pcm_device_stop(void) { return 0; }
#endif
