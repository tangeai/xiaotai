// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_SPI_API_VERSION_MAJOR 1U
#define XIAOTAI_SPI_API_VERSION_MINOR 0U
#define XIAOTAI_SPI_API_VERSION_PATCH 0U

typedef struct xiaotai_spi xiaotai_spi_t;

/* Fixed array stride. NULL tx clocks 0xff, NULL rx discards.
 * pulse_cs = 1 releases and reasserts before the next segment. */
typedef struct {
    const uint8_t *tx;
    uint8_t *rx;
    uint32_t bytes;
    uint32_t pulse_cs;
} xiaotai_spi_segment_t;

typedef struct {
    xiaotai_err_t (*open)(uint32_t controller, uint32_t cs, uint32_t mode,
                          uint32_t hz, xiaotai_spi_t **out);
    xiaotai_err_t (*transfer)(xiaotai_spi_t *, const xiaotai_spi_segment_t *segments,
                              uint32_t count, uint32_t timeout_ms);
    xiaotai_err_t (*close)(xiaotai_spi_t *);
} xiaotai_spi_ops_t;

#ifdef __cplusplus
}
#endif
