// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef enum { UART_ID_0 = 0 } uart_id_t;
typedef enum { UART_DATA_8_BITS = 8 } uart_data_bits_t;
typedef enum { UART_PARITY_NONE = 0 } uart_parity_t;
typedef enum { UART_STOP_BITS_1 = 1 } uart_stop_bits_t;
typedef enum { UART_FLOWCTRL_DISABLE = 0 } uart_flow_ctrl_t;
typedef enum { UART_SCLK_XTAL_26M = 0 } uart_src_clk_t;

typedef struct {
    uint32_t baud_rate;
    uart_data_bits_t data_bits;
    uart_parity_t parity;
    uart_stop_bits_t stop_bits;
    uart_flow_ctrl_t flow_ctrl;
    uart_src_clk_t src_clk;
} uart_config_t;

bk_err_t bk_uart_init(uart_id_t id, const uart_config_t *cfg);
int bk_uart_read_bytes(uart_id_t id, void *data, uint32_t size, uint32_t timeout_ms);
bk_err_t bk_uart_write_bytes(uart_id_t id, const void *data, uint32_t size);
