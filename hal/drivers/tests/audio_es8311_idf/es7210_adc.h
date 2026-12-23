// SPDX-License-Identifier: MIT
#pragma once
#include "esp_codec_dev.h"

enum { ES7210_MCLK_FROM_PAD, ES7210_SEL_MIC1 = 1, ES7210_SEL_MIC2 = 2, ES7210_SEL_MIC3 = 4, ES7210_SEL_MIC4 = 8 };
typedef struct {
    const audio_codec_ctrl_if_t *ctrl_if;
    int mic_selected, mclk_src, mclk_div;
} es7210_codec_cfg_t;
const audio_codec_if_t *fake_es7210_new(es7210_codec_cfg_t *cfg);
#define es7210_codec_new(cfg) fake_es7210_new(cfg)
