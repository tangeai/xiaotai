// SPDX-License-Identifier: MIT
#include "esp_heap_caps.h"
#include "bus_internal.h"
#include "bus_idf.h"
#ifdef BUS_CSI_QUEUE
#include "csi_internal.h"
#endif
#ifdef BUS_DVP_CAPTURE
#include "dvp_internal.h"
#endif
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include <limits.h>
#include <stdatomic.h>
#include <string.h>

static struct {
    bus_i2c_topology topology;
    i2c_master_bus_config_t cfg;
    i2c_master_bus_handle_t bus;
    xiaotai_mutex_t io_lock;
    atomic_bool io_lock_ready;
#if defined(BUS_DVP_CAPTURE) || defined(BUS_CSI_QUEUE)
    bool camera_bound;
#endif
} wires[BUS_PORTS];
static struct {
    bool routed;
    spi_bus_config_t cfg;
} serial[BUS_PORTS];

static int i2c_io_lock_ensure(uint32_t p)
{
    if (wires[p].io_lock_ready) return XIAOTAI_OK;
#ifdef BUS_DVP_CAPTURE
    /* First camera borrow can race the port's first bus open. Never
     * wait for a controller while holding the reservation registry. */
    int err = bus_registry_lock();
    if (err) return err;
    if (!wires[p].io_lock_ready) {
        err = xiaotai_mutex_init(&wires[p].io_lock);
        if (!err) wires[p].io_lock_ready = true;
    }
    bus_registry_unlock();
#else
    int err = xiaotai_mutex_init(&wires[p].io_lock);
    if (!err) wires[p].io_lock_ready = true;
#endif
    return err;
}

static int i2c_io_enter(uint32_t p, bus_budget b)
{
    if (p >= BUS_PORTS || !wires[p].io_lock_ready) return XIAOTAI_ERR_INVALID_STATE;
    if (!xiaotai_mutex_lock(&wires[p].io_lock, remaining(b))) return XIAOTAI_ERR_TIMEOUT;
    if (expired(b)) {
        xiaotai_mutex_unlock(&wires[p].io_lock);
        return XIAOTAI_ERR_TIMEOUT;
    }
    return XIAOTAI_OK;
}

int bus_route_i2c(uint32_t p, int sda, int scl, bus_i2c_topology topology)
{
    // IDF merges arbitration loss with timeout and can pulse SCL before
    // transmit returns. Reject unsafe wiring before even reserving pins.
    if (bus_check_topology(topology))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (p >= BUS_PORTS || p >= SOC_I2C_NUM || sda == scl || !GPIO_IS_VALID_OUTPUT_GPIO(sda) ||
        !GPIO_IS_VALID_OUTPUT_GPIO(scl))
        return XIAOTAI_ERR_INVALID_ARG;
    if (wires[p].topology != BUS_I2C_UNKNOWN)
        return XIAOTAI_ERR_BUSY;
    int err = bus_reserve_route(sda, scl, -1);
    if (err)
        return err;
    wires[p].cfg = (i2c_master_bus_config_t){.i2c_port = p,
                                             .sda_io_num = sda,
                                             .scl_io_num = scl,
                                             .clk_source = I2C_CLK_SRC_DEFAULT,
                                             .glitch_ignore_cnt = 7,
                                             .flags.enable_internal_pullup = true};
    wires[p].topology = topology;
    return 0;
}
#if defined(BUS_DVP_CAPTURE) || defined(BUS_CSI_QUEUE)
/* Board assembly may already own the master for the whole boot. Borrow
 * that handle, never create a second master or delete the board's one.
 * The native master serializes transactions with legacy devices. Port
 * transfers and video control sequences additionally share io_lock. */
static int camera_bus_lock(uint32_t p, void **native, uint32_t ms)
{
    if (p >= BUS_PORTS || p >= SOC_I2C_NUM) return XIAOTAI_ERR_NOT_FOUND;
    bus_budget budget = budget_start(ms);
    int err = i2c_io_lock_ensure(p);
    if (err) return err;
    err = i2c_io_enter(p, budget);
    if (err) return err;
    i2c_master_bus_handle_t bus = NULL;
    if (i2c_master_get_bus_handle(p, &bus) != ESP_OK || !bus ||
        (wires[p].bus && wires[p].bus != bus)) {
        xiaotai_mutex_unlock(&wires[p].io_lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    *native = bus;
    return XIAOTAI_OK;
}

#ifdef BUS_DVP_CAPTURE
bool dvp_controller_exists(uint32_t p) { return p < BUS_PORTS && p < SOC_I2C_NUM; }

int dvp_bus_begin(uint32_t p, uint32_t ms)
{
    void *native;
    return camera_bus_lock(p, &native, ms);
}

void dvp_bus_end(uint32_t p, bool bound)
{
    wires[p].camera_bound = bound;
    xiaotai_mutex_unlock(&wires[p].io_lock);
}
#else
int csi_bus_lock(uint32_t p, void **native)
{
    return camera_bus_lock(p, native, XIAOTAI_WAIT_FOREVER);
}

void csi_bus_unlock(uint32_t p, bool bind)
{
    if (bind) wires[p].camera_bound = true;
    xiaotai_mutex_unlock(&wires[p].io_lock);
}
#endif
#endif

int bus_i2c_start(uint32_t p)
{
#ifdef BUS_CSI_QUEUE
    if (wires[p].camera_bound) {
        void *bus = NULL;
        int err = csi_bus_lock(p, &bus);
        if (err) return err;
        wires[p].bus = bus;
        csi_bus_unlock(p, false);
        return XIAOTAI_OK;
    }
#endif
    if (bus_check_topology(wires[p].topology))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    int lock_err = i2c_io_lock_ensure(p);
    if (lock_err)
        return lock_err;
    if (!xiaotai_mutex_lock(&wires[p].io_lock, XIAOTAI_WAIT_FOREVER))
        return XIAOTAI_ERR_BUSY;
    int e = i2c_new_master_bus(&wires[p].cfg, &wires[p].bus);
    xiaotai_mutex_unlock(&wires[p].io_lock);
    return e == ESP_ERR_INVALID_STATE || e == ESP_ERR_NOT_FOUND ? XIAOTAI_ERR_BUSY : e;
}
int bus_i2c_stop(uint32_t p)
{
    if (p >= BUS_PORTS || !wires[p].io_lock_ready)
        return XIAOTAI_ERR_INVALID_STATE;
    if (!xiaotai_mutex_lock(&wires[p].io_lock, XIAOTAI_WAIT_FOREVER))
        return XIAOTAI_ERR_BUSY;
#if defined(BUS_CSI_QUEUE) || defined(BUS_DVP_CAPTURE)
    if (wires[p].camera_bound) {
        xiaotai_mutex_unlock(&wires[p].io_lock);
        return XIAOTAI_ERR_BUSY;
    }
#endif
    int e = wires[p].bus ? i2c_del_master_bus(wires[p].bus) : XIAOTAI_OK;
    if (!e)
        wires[p].bus = NULL;
    xiaotai_mutex_unlock(&wires[p].io_lock);
    return e;
}
int bus_i2c_io(xiaotai_i2c_t *d, uint32_t addr, const uint8_t *tx, uint32_t n, uint8_t *rx, uint32_t m,
               bus_budget b)
{
    if (!remaining(b))
        return XIAOTAI_ERR_TIMEOUT;
    int lock_err = i2c_io_enter(d->port, b);
    if (lock_err)
        return lock_err;
    i2c_master_bus_handle_t bus = wires[d->port].bus;
    if (!bus) {
        xiaotai_mutex_unlock(&wires[d->port].io_lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    // Use standard rates below the requested ceiling.
    i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7,
                               .device_address = addr,
                               .scl_speed_hz = d->hz >= 400000   ? 400000
                                               : d->hz >= 100000 ? 100000
                                                                 : 10000};
    i2c_master_dev_handle_t dev;
    int e = i2c_master_bus_add_device(bus, &cfg, &dev);
    if (e) {
        xiaotai_mutex_unlock(&wires[d->port].io_lock);
        return e;
    }
    uint32_t left = remaining(b);
    int timeout = left == UINT32_MAX ? -1 : left > INT_MAX ? INT_MAX : (int)left;
    if (!left)
        e = ESP_ERR_TIMEOUT;
    else if (n && m)
        e = i2c_master_transmit_receive(dev, tx, n, rx, m, timeout);
    else if (m)
        e = i2c_master_receive(dev, rx, m, timeout);
    else
        e = i2c_master_transmit(dev, tx, n, timeout);
    int cleanup = i2c_master_bus_rm_device(dev);
    xiaotai_mutex_unlock(&wires[d->port].io_lock);
    if (e == ESP_ERR_INVALID_RESPONSE || e == ESP_ERR_NOT_FOUND)
        return XIAOTAI_ERR_INVALID_RESPONSE;
    return e ? e : cleanup;
}

xiaotai_err_t bus_i2c_probe(xiaotai_i2c_t *d, uint32_t address, uint32_t timeout_ms)
{
    if (!d || address < 8u || address > 119u)
        return XIAOTAI_ERR_INVALID_ARG;
    if (d->port >= BUS_PORTS || !wires[d->port].io_lock_ready)
        return XIAOTAI_ERR_INVALID_STATE;
    bus_budget b = budget_start(timeout_ms);
    int lock_err = i2c_io_enter(d->port, b);
    if (lock_err)
        return lock_err;
    i2c_master_bus_handle_t bus = wires[d->port].bus;
    if (!bus) {
        xiaotai_mutex_unlock(&wires[d->port].io_lock);
        return XIAOTAI_ERR_INVALID_STATE;
    }
    uint32_t left = remaining(b);
    int timeout = left == UINT32_MAX ? -1 : left > INT_MAX ? INT_MAX : (int)left;
    esp_err_t e = (b.ms && !left) ? ESP_ERR_TIMEOUT : i2c_master_probe(bus, (uint16_t)address, timeout);
    xiaotai_mutex_unlock(&wires[d->port].io_lock);
    if (e == ESP_OK)
        return expired(b) ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
    if (e == ESP_ERR_TIMEOUT)
        return XIAOTAI_ERR_TIMEOUT;
    if (e == ESP_ERR_NOT_FOUND || e == ESP_ERR_INVALID_RESPONSE)
        return XIAOTAI_ERR_NOT_FOUND;
    return XIAOTAI_FAIL;
}

xiaotai_err_t bus_i2c_probe_first(xiaotai_i2c_t *d, const uint8_t *addresses, size_t count,
                                  uint32_t timeout_ms, uint8_t *found_out)
{
    if (!d || !addresses || !count || !found_out)
        return XIAOTAI_ERR_INVALID_ARG;
    for (size_t i = 0; i < count; ++i) {
        if (addresses[i] < 8u || addresses[i] > 119u)
            return XIAOTAI_ERR_INVALID_ARG;
    }
    bus_budget b = budget_start(timeout_ms);
    for (size_t i = 0; i < count; ++i) {
        uint32_t left = remaining(b);
        if (b.ms && !left)
            return XIAOTAI_ERR_TIMEOUT;
        xiaotai_err_t err = bus_i2c_probe(d, addresses[i], left);
        if (err == XIAOTAI_OK) {
            *found_out = addresses[i];
            return XIAOTAI_OK;
        }
        if (err != XIAOTAI_ERR_NOT_FOUND)
            return err;
    }
    return XIAOTAI_ERR_NOT_FOUND;
}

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
