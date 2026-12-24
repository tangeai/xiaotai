// SPDX-License-Identifier: MIT
/* Beken BK7258 I2C and SPI bus backends under port/common/bus.c.
 *
 * - I2C coordinates with camera SCCB via bk_i2c_shared_lock / acquire_hw so
 *   GPIO42/43 (default controller 2 / SIM_I2C1) is never torn down or raced
 *   between FT6336 touch transactions and DVP camera open/close.
 * - SPI transparently accelerates GPIO2/3/4 (LCD QSPI1/SPI1 wiring, D4) inside
 *   port/beken without exposing dual-controller handoff to L5/L6. */
#include "bus_internal.h"
#include "bus_bk.h"
#include "bk_internal.h"
#include "i2c_lock.h"

#include <driver/i2c.h>
#include <driver/i2c_types.h>
#include <driver/qspi.h>
#include <driver/spi.h>
#include <driver/spi_types.h>
#include <string.h>
#include "xiaotai/port/mem.h"

#define BK_GPIO_PIN_COUNT 56U

/* Per bk_avdk_smp 398cab28 ap/include/soc/bk7258/i2c_cap.h:23, BK7258 has only
 * 2 hardware I2C units (0..1); IDs >= SOC_I2C_UNIT_NUM (e.g. id=2 SIM_I2C1)
 * are simulated I2C handled exclusively by i2c_unified.c (init/deinit/memory_read/
 * memory_write). Calling hardware-only bk_i2c_master_write/read on id >= 2
 * indexes s_i2c[SOC_I2C_UNIT_NUM] out of bounds in i2c_driver.c! */
#ifndef SOC_I2C_UNIT_NUM
#define SOC_I2C_UNIT_NUM 2U
#endif

/* BK7258 QSPI1/LCD fast path pins (CLK=GPIO2, CS/DC=GPIO3, MOSI=GPIO4).
 * Per bk_avdk_smp 398cab28 qspi_struct.h:394 and qspi_ll.h:554-566,
 * qspi_hw_t.fifo_data has 61 32-bit words (244 bytes) and qspi_ll_io_write()
 * writes ceil(data_len / 4) words directly into hw->fifo_data without bounds
 * checks. Every indirect write MUST stage <= 244 bytes and trigger bk_qspi_command(). */
#define BK_QSPI1_CLK_PIN 2
#define BK_QSPI1_MOSI_PIN 4
#define BK_QSPI_FIFO_WORDS 61U
#define BK_QSPI_FIFO_BYTES (BK_QSPI_FIFO_WORDS * 4U)

typedef struct {
    bus_bk_i2c_topology_t topology;
    int sda;
    int scl;
} bk_i2c_route_t;

typedef struct {
    bool routed;
    bool qspi1_accel;
    int mosi;
    int miso;
    int clk;
} bk_spi_route_t;

static bk_i2c_route_t s_i2c_routes[BUS_PORTS];
static bk_spi_route_t s_spi_routes[BUS_PORTS];

static bool valid_bk_pin(int pin)
{
    return pin >= 0 && (uint32_t)pin < BK_GPIO_PIN_COUNT;
}

static xiaotai_err_t i2c_err_to_xiaotai(bk_err_t rc)
{
    switch (rc) {
    case BK_OK: return XIAOTAI_OK;
    case BK_ERR_I2C_ACK_TIMEOUT: return XIAOTAI_ERR_INVALID_RESPONSE;
    case BK_ERR_I2C_SCL_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    case BK_ERR_I2C_SM_BUS_BUSY: return XIAOTAI_ERR_BUSY;
    case BK_ERR_I2C_INVALID_ID: return XIAOTAI_ERR_NOT_FOUND;
    case BK_ERR_I2C_NOT_INIT:
    case BK_ERR_I2C_ID_NOT_INIT: return XIAOTAI_ERR_INVALID_STATE;
    default: return bk_err_to_xiaotai(rc);
    }
}

int bus_bk_route_i2c(uint32_t controller, int sda, int scl, bus_bk_i2c_topology_t topology)
{
    if (topology != BUS_BK_I2C_SINGLE_MASTER) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (controller >= BUS_PORTS || !valid_bk_pin(sda) || !valid_bk_pin(scl) || sda == scl) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (s_i2c_routes[controller].topology != BUS_BK_I2C_UNKNOWN) return XIAOTAI_ERR_BUSY;
    const int err = bus_reserve_route(sda, scl, -1);
    if (err != XIAOTAI_OK) return err;
    s_i2c_routes[controller] = (bk_i2c_route_t){
        .topology = topology,
        .sda = sda,
        .scl = scl,
    };
    return XIAOTAI_OK;
}

int bus_i2c_start(uint32_t port)
{
    if (port >= BUS_PORTS) return XIAOTAI_ERR_NOT_FOUND;
    if (s_i2c_routes[port].topology != BUS_BK_I2C_SINGLE_MASTER) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_err_t lock_err = bk_i2c_shared_lock(port, XIAOTAI_WAIT_FOREVER);
    if (lock_err != XIAOTAI_OK) return lock_err;
    const xiaotai_err_t err = bk_i2c_shared_acquire_hw(port, I2C_DEFAULT_BAUD_RATE);
    bk_i2c_shared_unlock(port);
    return err;
}

int bus_i2c_stop(uint32_t port)
{
    if (port >= BUS_PORTS) return XIAOTAI_ERR_NOT_FOUND;
    const xiaotai_err_t lock_err = bk_i2c_shared_lock(port, XIAOTAI_WAIT_FOREVER);
    if (lock_err != XIAOTAI_OK) return lock_err;
    const xiaotai_err_t err = bk_i2c_shared_release_hw(port);
    bk_i2c_shared_unlock(port);
    return err;
}

int bus_i2c_io(xiaotai_i2c_t *d, uint32_t addr, const uint8_t *tx, uint32_t n,
               uint8_t *rx, uint32_t m, bus_budget b)
{
    uint32_t left = remaining(b);
    if (!left) return XIAOTAI_ERR_TIMEOUT;

    const xiaotai_err_t lock_err = bk_i2c_shared_lock(d->port, left);
    if (lock_err != XIAOTAI_OK) return lock_err;

    left = remaining(b);
    if (!left) {
        bk_i2c_shared_unlock(d->port);
        return XIAOTAI_ERR_TIMEOUT;
    }

    const bool is_sim = (d->port >= SOC_I2C_UNIT_NUM);
    bk_err_t rc = BK_OK;
    if (is_sim) {
        /* Simulated I2C (id >= SOC_I2C_UNIT_NUM, e.g. id=2 SIM_I2C1 on GPIO42/43):
         * ONLY call i2c_unified.c memory_read / memory_write. Never invoke
         * hardware-only bk_i2c_master_write/read (which crash OOB on s_i2c[2]). */
        if (n > 0U && m > 0U) {
            if (n > 2U) {
                bk_i2c_shared_unlock(d->port);
                return XIAOTAI_ERR_NOT_SUPPORTED;
            }
            uint32_t mem_addr = tx[0];
            i2c_mem_addr_size_t addr_size = I2C_MEM_ADDR_SIZE_8BIT;
            if (n == 2U) {
                mem_addr = ((uint32_t)tx[0] << 8) | tx[1];
                addr_size = I2C_MEM_ADDR_SIZE_16BIT;
            }
            const i2c_mem_param_t param = {
                .dev_addr = addr,
                .mem_addr = mem_addr,
                .mem_addr_size = addr_size,
                .data = rx,
                .data_size = m,
                .timeout_ms = left,
            };
            rc = bk_i2c_memory_read((i2c_id_t)d->port, &param);
        } else if (n > 0U) {
            /* sim_i2c I2cMemWrite sends [ADDR|W][mem_addr][data[0..data_size-1]][STOP],
             * matching arbitrary 1..N byte register writes safely over SIM_I2C. */
            const i2c_mem_param_t param = {
                .dev_addr = addr,
                .mem_addr = tx[0],
                .mem_addr_size = I2C_MEM_ADDR_SIZE_8BIT,
                .data = (uint8_t *)(n > 1U ? (tx + 1U) : tx),
                .data_size = n - 1U,
                .timeout_ms = left,
            };
            rc = bk_i2c_memory_write((i2c_id_t)d->port, &param);
        } else {
            /* Pure read (n == 0, m > 0) has no register prefix; I2cMemRead always
             * transmits a register address, so reject cleanly instead of OOB call. */
            bk_i2c_shared_unlock(d->port);
            return XIAOTAI_ERR_NOT_SUPPORTED;
        }
    } else if (n > 0U && m > 0U) {
        /* Hardware I2C (0..SOC_I2C_UNIT_NUM-1): combined write-then-read. */
        if (n <= 2U) {
            uint32_t mem_addr = tx[0];
            i2c_mem_addr_size_t addr_size = I2C_MEM_ADDR_SIZE_8BIT;
            if (n == 2U) {
                mem_addr = ((uint32_t)tx[0] << 8) | tx[1];
                addr_size = I2C_MEM_ADDR_SIZE_16BIT;
            }
            const i2c_mem_param_t param = {
                .dev_addr = addr,
                .mem_addr = mem_addr,
                .mem_addr_size = addr_size,
                .data = rx,
                .data_size = m,
                .timeout_ms = left,
            };
            rc = bk_i2c_memory_read((i2c_id_t)d->port, &param);
        } else {
            rc = bk_i2c_master_write((i2c_id_t)d->port, addr, tx, n, left);
            if (rc == BK_OK) {
                left = remaining(b);
                rc = left ? bk_i2c_master_read((i2c_id_t)d->port, addr, rx, m, left)
                          : BK_ERR_TIMEOUT;
            }
        }
    } else if (n > 0U) {
        rc = bk_i2c_master_write((i2c_id_t)d->port, addr, tx, n, left);
    } else {
        rc = bk_i2c_master_read((i2c_id_t)d->port, addr, rx, m, left);
    }

    bk_i2c_shared_unlock(d->port);
    return i2c_err_to_xiaotai(rc);
}

int bus_bk_route_spi(uint32_t controller, int mosi, int miso, int clk)
{
    if (controller >= BUS_PORTS || !valid_bk_pin(mosi) || !valid_bk_pin(clk) ||
        (miso != -1 && !valid_bk_pin(miso)) || clk == mosi || clk == miso || mosi == miso) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    /* D4: BK7258 QSPI1 fast path pins (GPIO2 CLK + GPIO4 MOSI) map exclusively to
     * QSPI controller ID 1; reject controller 0/2/3 before reserving pins. */
    const bool qspi1_pins = (clk == BK_QSPI1_CLK_PIN && mosi == BK_QSPI1_MOSI_PIN);
    if (qspi1_pins && controller != 1U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (s_spi_routes[controller].routed) return XIAOTAI_ERR_BUSY;
    const int err = bus_reserve_route(mosi, clk, miso);
    if (err != XIAOTAI_OK) return err;

    /* Transparently enable QSPI1/SPI1 hardware acceleration when routed on
     * BK7258's GPIO2 (CLK) + GPIO4 (MOSI) write-only display bus (controller 1). */
    const bool qspi1_accel = (qspi1_pins && miso < 0);
    s_spi_routes[controller] = (bk_spi_route_t){
        .routed = true,
        .qspi1_accel = qspi1_accel,
        .mosi = mosi,
        .miso = miso,
        .clk = clk,
    };
    return XIAOTAI_OK;
}

static spi_polarity_t mode_cpol(uint32_t mode)
{
    return (mode & 2U) ? SPI_POLARITY_HIGH : SPI_POLARITY_LOW;
}

static spi_phase_t mode_cpha(uint32_t mode)
{
    return (mode & 1U) ? SPI_PHASE_2ND_EDGE : SPI_PHASE_1ST_EDGE;
}

int bus_spi_add(xiaotai_spi_t *d, bool first)
{
    const uint32_t p = d->port;
    if (p >= BUS_PORTS || !s_spi_routes[p].routed) return XIAOTAI_ERR_NOT_FOUND;
    if (d->hz < 10000U) return XIAOTAI_ERR_NOT_SUPPORTED;
    const bool native = d->cs != XIAOTAI_SPI_CS_EXTERNAL;
    if (native && !valid_bk_pin((int)d->cs)) return XIAOTAI_ERR_INVALID_ARG;

    if (first) {
        if (s_spi_routes[p].qspi1_accel) {
            bk_err_t qrc = bk_qspi_driver_init();
            if (qrc == BK_OK) {
                qrc = bk_qspi_init_by_freq((qspi_id_t)p, d->hz);
            }
            if (qrc != BK_OK) return bk_err_to_xiaotai(qrc);
        } else {
            const spi_config_t cfg = {
                .role = SPI_ROLE_MASTER,
                .bit_width = SPI_BIT_WIDTH_8BITS,
                .polarity = mode_cpol(d->mode),
                .phase = mode_cpha(d->mode),
                .wire_mode = SPI_4WIRE_MODE,
                .baud_rate = d->hz,
                .bit_order = SPI_MSB_FIRST,
            };
            const bk_err_t rc = bk_spi_init((spi_id_t)p, &cfg);
            if (rc != BK_OK) return bk_err_to_xiaotai(rc);
        }
    }

    if (native) {
        const int pin_err = bus_pin_setup(d->cs, XIAOTAI_GPIO_OUTPUT, 1U);
        if (pin_err != XIAOTAI_OK) {
            if (first) {
                if (s_spi_routes[p].qspi1_accel) {
                    (void)bk_qspi_deinit((qspi_id_t)p);
                } else {
                    (void)bk_spi_deinit((spi_id_t)p);
                }
            }
            return pin_err;
        }
    }
    d->device = &s_spi_routes[p];
    return XIAOTAI_OK;
}

int bus_spi_remove(xiaotai_spi_t *d, bool last)
{
    int err = XIAOTAI_OK;
    if (last && d->port < BUS_PORTS) {
        if (s_spi_routes[d->port].qspi1_accel) {
            err = bk_err_to_xiaotai(bk_qspi_deinit((qspi_id_t)d->port));
        } else {
            err = bk_err_to_xiaotai(bk_spi_deinit((spi_id_t)d->port));
        }
        if (err != XIAOTAI_OK) return err;
    }
    if (d->cs != XIAOTAI_SPI_CS_EXTERNAL) {
        (void)bus_pin_reset(d->cs);
    }
    d->device = NULL;
    return XIAOTAI_OK;
}

static int qspi_write_chunked(qspi_id_t id, const uint8_t *tx_buf, uint32_t bytes, bus_budget b)
{
    uint32_t offset = 0U;
    while (offset < bytes) {
        if (expired(b)) return XIAOTAI_ERR_TIMEOUT;
        const uint8_t cmd_byte = tx_buf[offset++];
        uint32_t data_len = bytes - offset;
        if (data_len > BK_QSPI_FIFO_BYTES) data_len = BK_QSPI_FIFO_BYTES;
        if (data_len > 0U) {
            uint32_t fifo_words[BK_QSPI_FIFO_WORDS];
            const uint32_t word_count = (data_len + 3U) / 4U;
            fifo_words[word_count - 1U] = 0U;
            memcpy(fifo_words, tx_buf + offset, data_len);
            const bk_err_t wrc = bk_qspi_write(id, fifo_words, data_len);
            if (wrc != BK_OK) return bk_err_to_xiaotai(wrc);
        }
        const qspi_cmd_t cmd = {
            .work_mode = INDIRECT_MODE,
            .op = QSPI_WRITE,
            .cmd = cmd_byte,
            .addr = 0U,
            .addr_len = 0U,
            .addr_wire_mode = QSPI_1WIRE,
            .dummy_cycle = 0U,
            .dummy_mode = 0U,
            .data_len = data_len,
            .data_wire_mode = QSPI_1WIRE,
            .device = QSPI_FLASH,
        };
        const bk_err_t crc = bk_qspi_command(id, &cmd);
        if (crc != BK_OK) return bk_err_to_xiaotai(crc);
        offset += data_len;
    }
    return XIAOTAI_OK;
}

int bus_spi_io(xiaotai_spi_t *d, const xiaotai_spi_segment_t *s, uint32_t count, bus_budget b)
{
    if (!d->device) return XIAOTAI_ERR_INVALID_STATE;
    if (!remaining(b)) return XIAOTAI_ERR_TIMEOUT;

    const bk_spi_route_t *route = (const bk_spi_route_t *)d->device;
    uint32_t fill = 0U;
    for (uint32_t i = 0U; i < count; ++i) {
        if (s[i].rx && route->miso < 0) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (!s[i].tx && s[i].bytes > fill) fill = s[i].bytes;
    }

    uint8_t *ones = fill ? (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_DMA, fill) : NULL;
    if (fill && !ones) return XIAOTAI_ERR_NO_MEM;
    if (fill) memset(ones, 0xFF, fill);

    const bool native = d->cs != XIAOTAI_SPI_CS_EXTERNAL;
    int err = XIAOTAI_OK;
    for (uint32_t i = 0U; i < count && err == XIAOTAI_OK; ++i) {
        if (expired(b)) {
            err = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (native && (i == 0U || s[i - 1U].pulse_cs)) {
            err = bus_pin_write(d->cs, 0U);
        }
        if (err == XIAOTAI_OK) {
            const uint8_t *tx_buf = s[i].tx ? s[i].tx : ones;
            if (route->qspi1_accel) {
                err = qspi_write_chunked((qspi_id_t)d->port, tx_buf, s[i].bytes, b);
            } else if (s[i].rx) {
                err = bk_err_to_xiaotai(
                    bk_spi_transmit((spi_id_t)d->port, tx_buf, s[i].bytes, s[i].rx, s[i].bytes));
            } else {
                err = bk_err_to_xiaotai(bk_spi_write_bytes((spi_id_t)d->port, tx_buf, s[i].bytes));
            }
        }
        if (native && s[i].pulse_cs && err == XIAOTAI_OK) {
            err = bus_pin_write(d->cs, 1U);
        }
    }

    if (native) {
        const int stop_err = bus_pin_write(d->cs, 1U);
        if (err == XIAOTAI_OK) err = stop_err;
    }
    xiaotai_mem_free(ones);
    return err;
}

#ifdef XIAOTAI_BEKEN_HOST_TEST
void bus_bk_test_reset(void)
{
    memset(s_i2c_routes, 0, sizeof(s_i2c_routes));
    memset(s_spi_routes, 0, sizeof(s_spi_routes));
}
#endif
