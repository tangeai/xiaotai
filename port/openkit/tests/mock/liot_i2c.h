// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

enum { LIOT_I2C_SUCCESS = 0, LIOT_STANDARD_MODE = 3 };
int liot_I2cInit(int, int);
int liot_I2cWrite(int, int, int, uint8_t *, int);
void liot_I2cRelease(int);
