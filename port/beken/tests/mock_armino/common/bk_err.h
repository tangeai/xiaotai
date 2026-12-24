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

/* Real bk_avdk_smp 398cab28 I2C error codes (driver/i2c_types.h). */
#define BK_ERR_I2C_BASE (-0x100)
#define BK_ERR_I2C_NOT_INIT (BK_ERR_I2C_BASE - 1)
#define BK_ERR_I2C_ID_NOT_INIT (BK_ERR_I2C_BASE - 2)
#define BK_ERR_I2C_SM_BUS_BUSY (BK_ERR_I2C_BASE - 3)
#define BK_ERR_I2C_ACK_TIMEOUT (BK_ERR_I2C_BASE - 4)
#define BK_ERR_I2C_CHECK_DEFCONFIG (BK_ERR_I2C_BASE - 5)
#define BK_ERR_I2C_SCL_TIMEOUT (BK_ERR_I2C_BASE - 6)
#define BK_ERR_I2C_INVALID_ID (BK_ERR_I2C_BASE - 7)

#define AVDK_ERR_OK 0
#define AVDK_ERR_GENERIC (-1)
