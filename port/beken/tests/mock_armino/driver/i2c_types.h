// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef enum {
    I2C_ID_0 = 0,
    I2C_ID_1 = 1,
    I2C_ID_2 = 2,
    I2C_ID_MAX,
} i2c_id_t;

#define I2C_BAUD_RATE_50KHZ 50000U
#define I2C_BAUD_RATE_100KHZ 100000U
#define I2C_BAUD_RATE_200KHZ 200000U
#define I2C_BAUD_RATE_400KHZ 400000U
#define I2C_DEFAULT_BAUD_RATE I2C_BAUD_RATE_100KHZ

typedef enum { I2C_ADDR_MODE_7BIT = 0, I2C_ADDR_MODE_10BIT = 1 } i2c_addr_mode_t;
typedef enum { I2C_MEM_ADDR_SIZE_8BIT = 0, I2C_MEM_ADDR_SIZE_16BIT = 1 } i2c_mem_addr_size_t;

typedef struct {
    uint32_t baud_rate;
    i2c_addr_mode_t addr_mode;
    uint16_t slave_addr;
} i2c_config_t;

typedef struct {
    uint32_t dev_addr;
    uint32_t mem_addr;
    i2c_mem_addr_size_t mem_addr_size;
    uint8_t *data;
    uint32_t data_size;
    uint32_t timeout_ms;
} i2c_mem_param_t;
