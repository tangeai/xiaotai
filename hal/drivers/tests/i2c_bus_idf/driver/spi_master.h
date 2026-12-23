// SPDX-License-Identifier: MIT
#pragma once
#include "driver/gpio.h"

enum { SPI_DMA_CH_AUTO = 3 };

typedef struct {
    int sclk_io_num;
    int mosi_io_num;
    int miso_io_num;
    int quadwp_io_num;
    int quadhd_io_num;
    int max_transfer_sz;
} spi_bus_config_t;

esp_err_t spi_bus_initialize(int host, const spi_bus_config_t *config, int dma_chan);
esp_err_t spi_bus_free(int host);
