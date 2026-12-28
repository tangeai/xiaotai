// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

/* BR28 startup only. One caller after SDK timer setup, before timed work.
 * Failure leaves the sampling timer unregistered. The caller may retry. */
bool byle_time_init(void);

/* Offline A040 receiver check only. Does not publish a BLE capability. */
bool byle_ble_rx_check(void);

/* Offline queue exercise only. Never opens a UART. */
bool byle_uart_tx_check(void);
