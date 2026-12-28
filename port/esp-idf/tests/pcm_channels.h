// SPDX-License-Identifier: MIT
#pragma once
#include "driver/i2s_std.h"
#include "soc/soc_caps.h"
#if SOC_I2S_SUPPORTS_TDM
#include "driver/i2s_tdm.h"
extern i2s_tdm_config_t tdm;
#endif

typedef struct {
    i2s_chan_info_t info;
    i2s_chan_config_t config;
    i2s_std_config_t std;
    i2s_callback_t event;
    void *ctx;
    int create_error, init_error, delete_error, disable_error, enable_error;
    unsigned live, disables, deletes, enables;
} channel_t;
extern channel_t tx_channel, rx_channel;
