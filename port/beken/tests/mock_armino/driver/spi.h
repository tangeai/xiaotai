// SPDX-License-Identifier: MIT
#pragma once
#include <driver/spi_types.h>

bk_err_t bk_spi_init(spi_id_t id, const spi_config_t *cfg);
bk_err_t bk_spi_deinit(spi_id_t id);
bk_err_t bk_spi_write_bytes(spi_id_t id, const void *data, uint32_t size);
bk_err_t bk_spi_transmit(spi_id_t id, const void *tx, uint32_t tx_size, void *rx, uint32_t rx_size);
