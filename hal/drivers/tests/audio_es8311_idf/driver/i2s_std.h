// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "driver/gpio.h"

typedef void *i2s_chan_handle_t;
typedef int i2s_event_data_t;
typedef int i2s_mclk_multiple_t;
typedef bool (*i2s_callback_t)(i2s_chan_handle_t, i2s_event_data_t *, void *);
typedef struct { i2s_callback_t on_recv_q_ovf, on_send_q_ovf; } i2s_event_callbacks_t;
typedef struct { int role, dma_desc_num, dma_frame_num; bool auto_clear; } i2s_chan_config_t;
typedef struct {
    struct { int mclk_multiple; } clk_cfg;
    struct { int slot_bit_width, ws_width; } slot_cfg;
    struct { int mclk, bclk, ws, dout, din; } gpio_cfg;
} i2s_std_config_t;

enum { I2S_GPIO_UNUSED = -1, I2S_ROLE_MASTER, I2S_ROLE_SLAVE, I2S_SLOT_BIT_WIDTH_32BIT = 32 };
#define I2S_CHANNEL_DEFAULT_CONFIG(port, mode) { .role = (mode) }
#define I2S_STD_CLK_DEFAULT_CONFIG(rate) {0}
#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(bits, mode) {0}

esp_err_t i2s_new_channel(const i2s_chan_config_t *cfg, i2s_chan_handle_t *tx, i2s_chan_handle_t *rx);
esp_err_t i2s_del_channel(i2s_chan_handle_t channel);
enum { I2S_DIR_RX, I2S_DIR_TX, I2S_COMM_MODE_STD, I2S_COMM_MODE_TDM };
typedef struct { bool is_enabled; int dir, mode, total_dma_buf_size; } i2s_chan_info_t;
esp_err_t i2s_channel_get_info(i2s_chan_handle_t channel, i2s_chan_info_t *info);
esp_err_t i2s_channel_init_std_mode(i2s_chan_handle_t channel, const i2s_std_config_t *cfg);
esp_err_t i2s_channel_register_event_callback(i2s_chan_handle_t channel, const i2s_event_callbacks_t *events, void *ctx);
esp_err_t i2s_channel_enable(i2s_chan_handle_t channel);
esp_err_t i2s_channel_disable(i2s_chan_handle_t channel);
int i2s_channel_read(void *, void *, size_t, size_t *, unsigned);
int i2s_channel_write(void *, const void *, size_t, size_t *, unsigned);
