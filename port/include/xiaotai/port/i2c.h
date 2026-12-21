// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_I2C_API_VERSION_MAJOR 1U
#define XIAOTAI_I2C_API_VERSION_MINOR 0U
#define XIAOTAI_I2C_API_VERSION_PATCH 0U

typedef struct xiaotai_i2c xiaotai_i2c_t;

/* Unshifted 7-bit address. One atomic write/read, repeated START between
 * nonempty phases, final STOP. Buffers borrowed only during transfer. */
typedef struct {
    xiaotai_err_t (*open)(uint32_t controller, uint32_t hz, xiaotai_i2c_t **out);
    xiaotai_err_t (*transfer)(xiaotai_i2c_t *, uint32_t address,
                              const uint8_t *tx, uint32_t tx_bytes,
                              uint8_t *rx, uint32_t rx_bytes, uint32_t timeout_ms);
    xiaotai_err_t (*close)(xiaotai_i2c_t *);
} xiaotai_i2c_ops_t;

#ifdef __cplusplus
}
#endif
