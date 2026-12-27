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

int audio_codec_delete_codec_if(const audio_codec_if_t *codec);
