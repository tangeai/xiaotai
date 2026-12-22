// SPDX-License-Identifier: MIT
#pragma once
#include "esp_codec_dev.h"

typedef struct { int port, addr, clock_speed_hz; void *bus_handle; } audio_codec_i2c_cfg_t;
typedef struct { int port; void *rx_handle, *tx_handle; } audio_codec_i2s_cfg_t;
#define audio_codec_new_i2s_data(cfg) ((void)(cfg), fake_handle_new())
#define audio_codec_new_i2c_ctrl(cfg) ((void)(cfg), fake_handle_new())
#define audio_codec_new_gpio() fake_handle_new()
#define audio_codec_delete_codec_if fake_handle_delete
#define audio_codec_delete_ctrl_if fake_handle_delete
#define audio_codec_delete_data_if fake_handle_delete
#define audio_codec_delete_gpio_if fake_handle_delete
