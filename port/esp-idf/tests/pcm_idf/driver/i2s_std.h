// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include "esp_err.h"

#include "driver/i2s_common.h"
typedef int i2s_event_data_t;
typedef int i2s_mclk_multiple_t;
typedef bool (*i2s_callback_t)(i2s_chan_handle_t, i2s_event_data_t *, void *);
typedef struct { i2s_callback_t on_recv_q_ovf, on_send_q_ovf; } i2s_event_callbacks_t;
typedef struct { unsigned id; int role, dma_desc_num, dma_frame_num; bool auto_clear; } i2s_chan_config_t;
typedef struct {
    struct { unsigned rate_hz; int mclk_multiple; } clk_cfg;
    struct { int bits, slots, slot_bit_width, ws_width; } slot_cfg;
    struct { int mclk, bclk, ws, dout, din; } gpio_cfg;
} i2s_std_config_t;

enum { I2S_DATA_BIT_WIDTH_16BIT = 16, I2S_DATA_BIT_WIDTH_32BIT = 32,
       I2S_SLOT_BIT_WIDTH_16BIT = 16, I2S_SLOT_MODE_STEREO = 2 };
enum { I2S_GPIO_UNUSED = -1, I2S_ROLE_MASTER, I2S_ROLE_SLAVE, I2S_SLOT_BIT_WIDTH_32BIT = 32 };
#define I2S_CHANNEL_DEFAULT_CONFIG(port, mode) { .id = (port), .role = (mode) }
#define I2S_STD_CLK_DEFAULT_CONFIG(rate) { .rate_hz = (rate) }
#define I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(width, mode) { .bits = (width), .slots = (mode) }

esp_err_t i2s_new_channel(const i2s_chan_config_t *cfg, i2s_chan_handle_t *tx, i2s_chan_handle_t *rx);
esp_err_t i2s_del_channel(i2s_chan_handle_t channel);
esp_err_t i2s_channel_init_std_mode(i2s_chan_handle_t channel, const i2s_std_config_t *cfg);
esp_err_t i2s_channel_register_event_callback(i2s_chan_handle_t channel, const i2s_event_callbacks_t *events, void *ctx);
