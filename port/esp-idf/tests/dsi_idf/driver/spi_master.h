// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

typedef struct spi_device_t *spi_device_handle_t;
enum { SPI2_HOST = 1, SPI_HOST_MAX = 3, SPI_DMA_CH_AUTO = 3 };

typedef struct {
    int mosi_io_num;
    int miso_io_num;
    int sclk_io_num;
    int quadwp_io_num;
    int quadhd_io_num;
    int max_transfer_sz;
} spi_bus_config_t;

typedef struct {
    uint8_t mode;
    int spics_io_num;
    int queue_size;
    int clock_speed_hz;
} spi_device_interface_config_t;

typedef struct {
    size_t length;
    const void *tx_buffer;
    void *rx_buffer;
} spi_transaction_t;

static inline esp_err_t spi_bus_initialize(uint32_t host, const spi_bus_config_t *cfg, int dma)
{
    (void)host; (void)cfg; (void)dma;
    return ESP_OK;
}
static inline esp_err_t spi_bus_free(uint32_t host) { (void)host; return ESP_OK; }
static inline esp_err_t spi_bus_add_device(uint32_t host, const spi_device_interface_config_t *cfg,
                                           spi_device_handle_t *out)
{
    (void)host; (void)cfg;
    *out = (spi_device_handle_t)1;
    return ESP_OK;
}
static inline esp_err_t spi_bus_remove_device(spi_device_handle_t dev) { (void)dev; return ESP_OK; }
static inline esp_err_t spi_device_get_actual_freq(spi_device_handle_t dev, int *khz)
{
    (void)dev;
    *khz = 1000;
    return ESP_OK;
}
static inline esp_err_t spi_device_transmit(spi_device_handle_t dev, spi_transaction_t *t)
{
    (void)dev; (void)t;
    return ESP_OK;
}
