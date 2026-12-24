// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef uint32_t spi_id_t;
typedef uint32_t qspi_id_t;

typedef enum { SPI_ROLE_MASTER = 0 } spi_role_t;
typedef enum { SPI_BIT_WIDTH_8BITS = 0 } spi_bit_width_t;
typedef enum { SPI_POLARITY_LOW = 0, SPI_POLARITY_HIGH = 1 } spi_polarity_t;
typedef enum { SPI_PHASE_1ST_EDGE = 0, SPI_PHASE_2ND_EDGE = 1 } spi_phase_t;
typedef enum { SPI_4WIRE_MODE = 0 } spi_wire_mode_t;
typedef enum { SPI_MSB_FIRST = 0 } spi_bit_order_t;

typedef struct {
    spi_role_t role;
    spi_bit_width_t bit_width;
    spi_polarity_t polarity;
    spi_phase_t phase;
    spi_wire_mode_t wire_mode;
    uint32_t baud_rate;
    spi_bit_order_t bit_order;
} spi_config_t;
