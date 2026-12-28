// SPDX-License-Identifier: MIT
#include "esp_heap_caps.h"
#include "bus_internal.h"
#include "bus_idf.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include <limits.h>
#include <string.h>

static struct {
    bool routed;
    spi_bus_config_t cfg;
} serial[BUS_PORTS];

int bus_route_spi(uint32_t p, int mosi, int miso, int clk)
{
    if (p >= BUS_PORTS || p < SPI2_HOST || p >= SPI_HOST_MAX || !GPIO_IS_VALID_OUTPUT_GPIO(clk) ||
        !GPIO_IS_VALID_OUTPUT_GPIO(mosi) || (miso != -1 && !GPIO_IS_VALID_GPIO(miso)) || clk == mosi ||
        clk == miso || mosi == miso)
        return XIAOTAI_ERR_INVALID_ARG;
    if (serial[p].routed)
        return XIAOTAI_ERR_BUSY;
    int err = bus_reserve_route(mosi, clk, miso);
    if (err)
        return err;
    serial[p].cfg = (spi_bus_config_t){.mosi_io_num = mosi,
                                       .miso_io_num = miso,
                                       .sclk_io_num = clk,
                                       .quadwp_io_num = -1,
                                       .quadhd_io_num = -1,
                                       .max_transfer_sz = BUS_BYTES};
    serial[p].routed = true;
    return 0;
}
int bus_spi_add(xiaotai_spi_t *d, bool first)
{
    uint32_t p = d->port;
    if (!serial[p].routed)
        return XIAOTAI_ERR_NOT_FOUND;
    if (d->hz < 10000)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    bool native = d->cs != XIAOTAI_SPI_CS_EXTERNAL;
    if (native && !GPIO_IS_VALID_OUTPUT_GPIO((int)d->cs))
        return XIAOTAI_ERR_INVALID_ARG;
    if (first) {
        int e = spi_bus_initialize(p, &serial[p].cfg, SPI_DMA_CH_AUTO);
        if (e)
            return e == ESP_ERR_INVALID_STATE ? XIAOTAI_ERR_BUSY : e;
    }
    // Software-controlled native CS keeps selection across arbitrary segments
    // and guarantees an explicit deassert on all synchronous error paths.
    spi_device_interface_config_t cfg = {.mode = d->mode,
                                         .spics_io_num = -1,
                                         .queue_size = 1,
                                         .clock_speed_hz =
                                             d->hz >= 50000000 ? 40000000 : (int)(d->hz * 3 / 4)};
    spi_device_handle_t dev;
    int e = spi_bus_add_device(p, &cfg, &dev);
    if (!e) {
        int khz;
        e = spi_device_get_actual_freq(dev, &khz);
        if (!e && (uint64_t)(khz + 1) * 1000 > d->hz)
            e = XIAOTAI_ERR_NOT_SUPPORTED;
        if (!e && native)
            e = bus_pin_setup(d->cs, 1, 1);
        if (!e) {
            d->device = dev;
            return 0;
        }
        spi_bus_remove_device(dev);
    }
    if (first)
        spi_bus_free(p);
    return e == ESP_ERR_NOT_FOUND ? XIAOTAI_ERR_BUSY : e;
}
int bus_spi_remove(xiaotai_spi_t *d, bool last)
{
    int e = d->device ? spi_bus_remove_device(d->device) : 0;
    if (e)
        return e;
    d->device = NULL;
    if (last && (e = spi_bus_free(d->port)))
        return e;
    if (d->cs != XIAOTAI_SPI_CS_EXTERNAL)
        bus_pin_reset(d->cs);
    return 0;
}
int bus_spi_io(xiaotai_spi_t *d, const xiaotai_spi_segment_t *s, uint32_t count, bus_budget b)
{
    if (!d->device)
        return XIAOTAI_ERR_INVALID_STATE;
    if (!remaining(b))
        return XIAOTAI_ERR_TIMEOUT;
    uint32_t fill = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (s[i].rx && serial[d->port].cfg.miso_io_num < 0)
            return XIAOTAI_ERR_NOT_SUPPORTED;
        if (!s[i].tx && s[i].bytes > fill)
            fill = s[i].bytes;
    }
    uint8_t *ones = fill ? heap_caps_malloc(fill, MALLOC_CAP_DMA) : NULL;
    if (fill && !ones)
        return XIAOTAI_ERR_NO_MEM;
    if (fill)
        memset(ones, 255, fill);
    bool native = d->cs != XIAOTAI_SPI_CS_EXTERNAL;
    int e = 0;
    for (uint32_t i = 0; i < count && !e; i++) {
        if (expired(b)) {
            e = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (native && (!i || s[i - 1].pulse_cs))
            e = bus_pin_write(d->cs, 0);
        spi_transaction_t t = {
            .length = s[i].bytes * 8, .tx_buffer = s[i].tx ? s[i].tx : ones, .rx_buffer = s[i].rx};
        // This controller has no outside clients. Drain before releasing any
        // caller buffer even if the deadline passes while DMA is in flight.
        if (!e)
            e = spi_device_transmit(d->device, &t);
        if (native && s[i].pulse_cs && !e)
            e = bus_pin_write(d->cs, 1);
    }
    if (native) {
        int stop = bus_pin_write(d->cs, 1);
        if (!e)
            e = stop;
    }
    free(ones);
    return e;
}
