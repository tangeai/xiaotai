// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
enum { I2S_DIR_RX, I2S_DIR_TX, I2S_COMM_MODE_STD, I2S_COMM_MODE_TDM };
typedef struct {
    int dir, mode;
    bool is_enabled;
    uint32_t total_dma_buf_size, bclk_hz, mclk_hz;
} i2s_chan_info_t;
typedef i2s_chan_info_t *i2s_chan_handle_t;
int i2s_channel_get_info(i2s_chan_handle_t channel, i2s_chan_info_t *info);
int i2s_channel_enable(i2s_chan_handle_t channel);
int i2s_channel_disable(i2s_chan_handle_t channel);
int i2s_channel_read(i2s_chan_handle_t channel, void *data, size_t size, size_t *done, uint32_t timeout);
int i2s_channel_write(i2s_chan_handle_t channel, const void *data, size_t size, size_t *done, uint32_t timeout);
