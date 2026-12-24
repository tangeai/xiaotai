// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef enum {
    MAC_TYPE_BASE = 0,
} mac_type_t;

bk_err_t bk_get_mac(uint8_t *mac, mac_type_t type);
void bk_reboot(void);
void bk_set_printf_enable(uint8_t enable);
void bk_set_printf_sync(uint8_t enable);
