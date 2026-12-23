// SPDX-License-Identifier: MIT
#pragma once
#include "esp_codec_dev.h"

#define ES8311_CODEC_DEFAULT_ADDR 0x30
typedef struct {
    const audio_codec_ctrl_if_t *ctrl_if;
    const audio_codec_gpio_if_t *gpio_if;
    int pa_pin, codec_mode, mclk_div;
    bool use_mclk, no_dac_ref;
    struct { float pa_voltage, codec_dac_voltage; } hw_gain;
} es8311_codec_cfg_t;
const audio_codec_if_t *fake_es8311_new(es8311_codec_cfg_t *cfg);
#define es8311_codec_new(cfg) fake_es8311_new(cfg)
