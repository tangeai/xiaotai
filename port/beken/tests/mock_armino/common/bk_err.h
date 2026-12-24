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

/* Real bk_avdk_smp 398cab28 GPIO error codes (common/bk_err.h + driver/gpio_types.h). */
#define BK_ERR_GPIO_BASE (-0x2000)
#define BK_ERR_GPIO_CHAN_ID (BK_ERR_GPIO_BASE - 1)
#define BK_ERR_GPIO_INVALID_MODE (BK_ERR_GPIO_BASE - 2)
#define BK_ERR_GPIO_NOT_INPUT_MODE (BK_ERR_GPIO_BASE - 3)
#define BK_ERR_GPIO_SET_INVALID_FUNC_MODE (BK_ERR_GPIO_BASE - 4)
#define BK_ERR_GPIO_INVALID_INT_TYPE (BK_ERR_GPIO_BASE - 5)
#define BK_ERR_GPIOS_MAP_NONE (BK_ERR_GPIO_BASE - 6)
#define BK_ERR_GPIO_NOT_OUTPUT_MODE (BK_ERR_GPIO_BASE - 7)
#define BK_ERR_GPIO_BITS_NUM (BK_ERR_GPIO_BASE - 8)
#define BK_ERR_GPIO_INTERNAL_USED (BK_ERR_GPIO_BASE - 9)
#define BK_ERR_GPIO_MAP_PWMS_CHAN (BK_ERR_GPIO_BASE - 10)
#define BK_ERR_GPIO_INVALID_ID (BK_ERR_GPIO_BASE - 11)
#define BK_ERR_GPIO_INVALID_OPERATE (BK_ERR_GPIO_BASE - 14)

#define AVDK_ERR_OK 0
#define AVDK_ERR_GENERIC (-1)
