// SPDX-License-Identifier: MIT
#pragma once
/* Minimal mock of bk_avdk_smp 398cab28 ap/include/components/shell_task.h. */
#include <stdint.h>

int shell_log_raw_data(const uint8_t *data, uint16_t data_len);
