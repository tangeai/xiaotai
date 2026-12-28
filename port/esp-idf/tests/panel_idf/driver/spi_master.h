// SPDX-License-Identifier: MIT
#pragma once
#include "esp_err.h"

enum { SPI2_HOST = 1, SPI_HOST_MAX = 3, SPI_DMA_CH_AUTO = 3 };

typedef struct {
    int sclk_io_num;
    int mosi_io_num;
    int miso_io_num;
    int quadwp_io_num;
    int quadhd_io_num;
    int max_transfer_sz;
    int data0_io_num, data1_io_num, data2_io_num, data3_io_num;
} spi_bus_config_t;

esp_err_t spi_bus_initialize(int host, const spi_bus_config_t *config, int dma_chan);
esp_err_t spi_bus_free(int host);
