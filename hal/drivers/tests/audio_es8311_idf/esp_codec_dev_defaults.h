// SPDX-License-Identifier: MIT
#pragma once
#include "esp_codec_dev.h"

#define CONFIG_CODEC_AW88298_SUPPORT 1
typedef struct {
    const audio_codec_ctrl_if_t *ctrl_if;
    int reset_pin;
    struct { float pa_gain; } hw_gain;
} aw88298_codec_cfg_t;
const audio_codec_if_t *aw88298_codec_new(aw88298_codec_cfg_t *cfg);

typedef struct { int port, addr, clock_speed_hz; void *bus_handle; } audio_codec_i2c_cfg_t;
typedef struct { int port; void *rx_handle, *tx_handle; } audio_codec_i2s_cfg_t;
#define audio_codec_new_i2s_data(cfg) ((void)(cfg), fake_handle_new())
#define audio_codec_new_i2c_ctrl(cfg) ((void)(cfg), fake_handle_new())
#define audio_codec_new_gpio() fake_handle_new()
#define audio_codec_delete_codec_if fake_handle_delete
#define audio_codec_delete_ctrl_if fake_ctrl_delete
#define audio_codec_delete_data_if fake_handle_delete
#define audio_codec_delete_gpio_if fake_handle_delete
