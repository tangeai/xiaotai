// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef int bk_err_t;
typedef int avdk_err_t;

#define BK_OK 0
#define BK_FAIL (-1)
#define BK_ERR_NO_MEM (-2)
#define BK_ERR_PARAM (-3)
#define BK_ERR_TIMEOUT (-4)
#define BK_ERR_BUSY (-5)
#define BK_ERR_NOT_FOUND (-6)
#define BK_ERR_NOT_INIT (-7)
#define BK_ERR_STATE (-8)
#define BK_ERR_NOT_SUPPORT (-9)
#define BK_ERR_I2C_ACK_TIMEOUT (-10)
#define BK_ERR_I2C_NACK (-11)

#define AVDK_ERR_OK 0
#define AVDK_ERR_GENERIC (-1)
