// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#define CFG_USER_DEFINE_BEGIN 1
#define CFG_USER_DEFINE_END 49
enum { VM_READ_DATA_ERR = -252, VM_WRITE_OVERFLOW = -251, VM_NOT_INIT = -250 };

int syscfg_read(uint16_t id, void *data, uint16_t len);
int syscfg_write(uint16_t id, void *data, uint16_t len);
