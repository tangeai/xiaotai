// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

typedef void audio_codec_ctrl_if_t;
typedef void audio_codec_gpio_if_t;
typedef void audio_codec_data_if_t;
typedef void *esp_codec_dev_handle_t;
typedef struct { int bits_per_sample, channel, sample_rate, mclk_multiple; } esp_codec_dev_sample_info_t;
typedef struct audio_codec_if audio_codec_if_t;
struct audio_codec_if {
    int (*mute)(const audio_codec_if_t *, bool);
    int (*enable)(const audio_codec_if_t *, bool);
    int (*set_fs)(const audio_codec_if_t *, esp_codec_dev_sample_info_t *);
    int (*set_mic_channel_gain)(const audio_codec_if_t *, int, float);
    int (*set_vol)(const audio_codec_if_t *, float);
};
typedef struct {
    int dev_type;
    const audio_codec_if_t *codec_if;
    const audio_codec_data_if_t *data_if;
} esp_codec_dev_cfg_t;

enum { ESP_CODEC_DEV_OK, ESP_CODEC_DEV_TYPE_IN_OUT, ESP_CODEC_DEV_WORK_MODE_DAC, ESP_CODEC_DEV_WORK_MODE_BOTH };
void *fake_handle_new(void);
void fake_handle_delete(const void *handle);
#define esp_codec_dev_new(cfg) ((void)(cfg), fake_handle_new())
#define esp_codec_dev_delete fake_handle_delete
#define esp_codec_dev_open(device, fs) ((void)(fs), ESP_CODEC_DEV_OK)
#define esp_codec_dev_close(device) ((void)(device))
#define esp_codec_dev_set_in_gain(device, gain) ESP_CODEC_DEV_OK
#define esp_codec_dev_set_out_vol(device, vol) ESP_CODEC_DEV_OK
#define esp_codec_dev_set_out_mute(device, mute) ESP_CODEC_DEV_OK
