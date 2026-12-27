// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include "driver/i2s_std.h"

#define SOC_I2S_SUPPORTS_TDM 1

enum {
    I2S_DATA_BIT_WIDTH_16BIT = 16,
    I2S_SLOT_BIT_WIDTH_16BIT = 16,
    I2S_SLOT_MODE_STEREO = 2,
    I2S_TDM_SLOT0 = 1 << 0,
    I2S_TDM_SLOT1 = 1 << 1,
    I2S_TDM_SLOT2 = 1 << 2,
    I2S_TDM_SLOT3 = 1 << 3,
};

typedef struct {
    struct {
        int mclk_multiple;
    } clk_cfg;
    struct {
        int slot_bit_width;
        unsigned total_slot;
        unsigned ws_width;
        bool left_align;
    } slot_cfg;
    struct {
        int mclk, bclk, ws, dout, din;
    } gpio_cfg;
} i2s_tdm_config_t;

#define I2S_TDM_CLK_DEFAULT_CONFIG(rate) { .mclk_multiple = 256 }
#define I2S_TDM_PHILIPS_SLOT_DEFAULT_CONFIG(bits, mode, mask) { .slot_bit_width = (bits) }
#define i2s_channel_init_tdm_mode(channel, cfg) (((i2s_chan_info_t *)(channel))->mode = I2S_COMM_MODE_TDM, (void)(cfg), ESP_OK)
