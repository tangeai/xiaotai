// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "driver/gpio.h"

typedef enum {
    AUDIO_CODEC_CTRL_NONE = 0,
    AUDIO_CODEC_CTRL_I2C,
    AUDIO_CODEC_CTRL_SPI,
} audio_codec_ctrl_type_t;

typedef struct {
    audio_codec_ctrl_type_t type;
    union {
        struct {
            uint16_t addr;
            uint8_t port;
        } i2c;
        struct {
            int16_t cs_pin;
        } spi;
    };
} audio_codec_ctrl_info_t;

typedef struct audio_codec_ctrl_if_t audio_codec_ctrl_if_t;
struct audio_codec_ctrl_if_t {
    int (*open)(const audio_codec_ctrl_if_t *ctrl, void *cfg, int cfg_size);
    bool (*is_open)(const audio_codec_ctrl_if_t *ctrl);
    int (*read_reg)(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len);
    int (*write_reg)(const audio_codec_ctrl_if_t *ctrl, int reg, int reg_len, void *data, int data_len);
    int (*get_info)(const audio_codec_ctrl_if_t *ctrl, audio_codec_ctrl_info_t *info);
    int (*close)(const audio_codec_ctrl_if_t *ctrl);
};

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

enum {
    ESP_CODEC_DEV_OK = 0,
    ESP_CODEC_DEV_DRV_ERR = ESP_FAIL,
    ESP_CODEC_DEV_INVALID_ARG = ESP_ERR_INVALID_ARG,
    ESP_CODEC_DEV_NOT_SUPPORT = ESP_ERR_NOT_SUPPORTED,
    ESP_CODEC_DEV_WRONG_STATE = ESP_ERR_INVALID_STATE,
    ESP_CODEC_DEV_WRITE_FAIL = 0x10D,
    ESP_CODEC_DEV_READ_FAIL = 0x10E,
    ESP_CODEC_DEV_TYPE_IN_OUT = 3,
    ESP_CODEC_DEV_WORK_MODE_DAC = 2,
    ESP_CODEC_DEV_WORK_MODE_BOTH = 3,
};
void *fake_handle_new(void);
void fake_handle_delete(const void *handle);
int fake_ctrl_delete(const audio_codec_ctrl_if_t *ctrl);
#define esp_codec_dev_new(cfg) ((void)(cfg), fake_handle_new())
#define esp_codec_dev_delete fake_handle_delete
#define esp_codec_dev_open(device, fs) ((void)(fs), ESP_CODEC_DEV_OK)
int esp_codec_dev_close(esp_codec_dev_handle_t device);
int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t device, float gain);
#define esp_codec_dev_set_out_vol(device, vol) ESP_CODEC_DEV_OK
#define esp_codec_dev_set_out_mute(device, mute) ESP_CODEC_DEV_OK
