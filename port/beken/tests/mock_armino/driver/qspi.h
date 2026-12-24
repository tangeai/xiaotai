// SPDX-License-Identifier: MIT
#pragma once
#include <driver/spi_types.h>

bk_err_t bk_qspi_driver_init(void);
bk_err_t bk_qspi_write(qspi_id_t id, const void *data, uint32_t size);
