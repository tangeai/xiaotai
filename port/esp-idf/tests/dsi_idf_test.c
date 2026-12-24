// SPDX-License-Identifier: MIT
/* Host tests for port/esp-idf/dsi_idf.c (MIPI-DSI + LDO3 2.5V + DPI display
 * stream) and port/esp-idf/bus_idf.c (serialized I2C address probe for GT911
 * 0x5D/0x14 and ES7210 0x40..0x43). Compiled twice: default (DSI enabled) and
 * XIAOTAI_TEST_NO_MIPI_DSI (non-DSI targets such as ESP32-S3/C3/S31). */
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bus_idf.h"
#include "bus_internal.h"
#include "driver/i2c_master.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "xiaotai/port/display.h"
#include "xiaotai/port/dsi.h"
#include "xiaotai/port/os.h"

/* ----------------------------------------------------- minimal bus.c hooks */

static pthread_mutex_t s_reg_lock = PTHREAD_MUTEX_INITIALIZER;
int bus_registry_lock(void) { return pthread_mutex_lock(&s_reg_lock) == 0 ? XIAOTAI_OK : XIAOTAI_FAIL; }
void bus_registry_unlock(void) { (void)pthread_mutex_unlock(&s_reg_lock); }
int bus_pin_setup(uint32_t pin, uint32_t dir, uint32_t level) { (void)pin; (void)dir; (void)level; return 0; }
int bus_pin_read(uint32_t pin, uint32_t *level) { (void)pin; *level = 0; return 0; }
int bus_pin_write(uint32_t pin, uint32_t level) { (void)pin; (void)level; return 0; }
int bus_pin_reset(uint32_t pin) { (void)pin; return 0; }
int bus_watch(uint32_t pin, uint32_t edges, xiaotai_gpio_irq_t fn, void *ctx)
{
    (void)pin; (void)edges; (void)fn; (void)ctx;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
int bus_unwatch(uint32_t pin, bus_budget b) { (void)pin; (void)b; return 0; }
int bus_wave_set(xiaotai_pwm_t *d, uint32_t hz, uint32_t duty, uint32_t *f, uint32_t *p)
{
    (void)d; (void)hz; (void)duty; (void)f; (void)p;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
int bus_wave_stop(xiaotai_pwm_t *d) { (void)d; return 0; }

/* ----------------------------------------------------- mock IDF DSI + LDO */

static struct {
    int ldo_live;
    int ldo_acquires;
    int ldo_releases;
    int last_ldo_chan;
    int last_ldo_mv;
    esp_err_t ldo_acquire_err;
    esp_err_t ldo_release_err;

    int bus_live;
    int last_lanes;
    float last_lane_mbps;
    esp_err_t new_bus_err;
    esp_err_t del_bus_err;

    int io_live;
    unsigned dcs_calls;
    uint8_t last_cmd;
    uint8_t last_params[32];
    size_t last_param_len;
    esp_err_t new_io_err;
    esp_err_t tx_param_err;
    esp_err_t del_io_err;

    int dpi_live;
    uint32_t last_h, last_v;
    uint8_t last_fbs;
    bool dma2d_enabled;
    bool panel_inited;
    esp_lcd_dpi_panel_color_trans_done_cb_t done_cb;
    void *done_ctx;
    bool fire_done_on_draw;
    unsigned draw_calls;
    int last_x0, last_y0, last_x1, last_y1;
    uint16_t captured_pixels[64];
    esp_err_t new_dpi_err;
    esp_err_t reg_cb_err;
    esp_err_t dma2d_err;
    esp_err_t panel_init_err;
    esp_err_t draw_err;
    esp_err_t del_dpi_err;
} s_dsi_mock;

static int s_ldo_token, s_bus_token, s_io_token, s_dpi_token;

esp_err_t esp_ldo_acquire_channel(const esp_ldo_channel_config_t *config, esp_ldo_channel_handle_t *out_handle)
{
    assert(config && out_handle);
    s_dsi_mock.last_ldo_chan = config->chan_id;
    s_dsi_mock.last_ldo_mv = config->voltage_mv;
    if (s_dsi_mock.ldo_acquire_err != ESP_OK) return s_dsi_mock.ldo_acquire_err;
    ++s_dsi_mock.ldo_acquires;
    ++s_dsi_mock.ldo_live;
    *out_handle = (esp_ldo_channel_handle_t)&s_ldo_token;
    return ESP_OK;
}

esp_err_t esp_ldo_release_channel(esp_ldo_channel_handle_t chan)
{
    assert(chan == (esp_ldo_channel_handle_t)&s_ldo_token && s_dsi_mock.ldo_live > 0);
    if (s_dsi_mock.ldo_release_err != ESP_OK) return s_dsi_mock.ldo_release_err;
    --s_dsi_mock.ldo_live;
    ++s_dsi_mock.ldo_releases;
    return ESP_OK;
}

esp_err_t esp_lcd_new_dsi_bus(const esp_lcd_dsi_bus_config_t *bus_config, esp_lcd_dsi_bus_handle_t *ret_bus)
{
    assert(bus_config && ret_bus);
    s_dsi_mock.last_lanes = bus_config->num_data_lanes;
    s_dsi_mock.last_lane_mbps = bus_config->lane_bit_rate_mbps;
    if (s_dsi_mock.new_bus_err != ESP_OK) return s_dsi_mock.new_bus_err;
    ++s_dsi_mock.bus_live;
    *ret_bus = (esp_lcd_dsi_bus_handle_t)&s_bus_token;
    return ESP_OK;
}

esp_err_t esp_lcd_del_dsi_bus(esp_lcd_dsi_bus_handle_t bus)
{
    assert(bus == (esp_lcd_dsi_bus_handle_t)&s_bus_token && s_dsi_mock.bus_live > 0);
    if (s_dsi_mock.del_bus_err != ESP_OK) return s_dsi_mock.del_bus_err;
    --s_dsi_mock.bus_live;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_io_dbi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dbi_io_config_t *io_config,
                                   esp_lcd_panel_io_handle_t *ret_io)
{
    assert(bus == (esp_lcd_dsi_bus_handle_t)&s_bus_token && io_config && ret_io);
    assert(io_config->lcd_cmd_bits == 8 && io_config->lcd_param_bits == 8);
    if (s_dsi_mock.new_io_err != ESP_OK) return s_dsi_mock.new_io_err;
    ++s_dsi_mock.io_live;
    *ret_io = (esp_lcd_panel_io_handle_t)&s_io_token;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_io_tx_param(esp_lcd_panel_io_handle_t io, int lcd_cmd, const void *param, size_t param_size)
{
    assert(io == (esp_lcd_panel_io_handle_t)&s_io_token && s_dsi_mock.io_live == 1);
    ++s_dsi_mock.dcs_calls;
    s_dsi_mock.last_cmd = (uint8_t)lcd_cmd;
    s_dsi_mock.last_param_len = param_size;
    if (param_size > 0 && param_size <= sizeof(s_dsi_mock.last_params)) {
        assert(param != NULL);
        memcpy(s_dsi_mock.last_params, param, param_size);
    }
    return s_dsi_mock.tx_param_err;
}

esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io)
{
    assert(io == (esp_lcd_panel_io_handle_t)&s_io_token && s_dsi_mock.io_live > 0);
    if (s_dsi_mock.del_io_err != ESP_OK) return s_dsi_mock.del_io_err;
    --s_dsi_mock.io_live;
    return ESP_OK;
}

esp_err_t esp_lcd_new_panel_dpi(esp_lcd_dsi_bus_handle_t bus, const esp_lcd_dpi_panel_config_t *panel_config,
                                esp_lcd_panel_handle_t *ret_panel)
{
    assert(bus == (esp_lcd_dsi_bus_handle_t)&s_bus_token && panel_config && ret_panel);
    s_dsi_mock.last_h = panel_config->video_timing.h_size;
    s_dsi_mock.last_v = panel_config->video_timing.v_size;
    s_dsi_mock.last_fbs = panel_config->num_fbs;
    if (s_dsi_mock.new_dpi_err != ESP_OK) return s_dsi_mock.new_dpi_err;
    ++s_dsi_mock.dpi_live;
    *ret_panel = (esp_lcd_panel_handle_t)&s_dpi_token;
    return ESP_OK;
}

esp_err_t esp_lcd_dpi_panel_register_event_callbacks(esp_lcd_panel_handle_t dpi_panel,
                                                     const esp_lcd_dpi_panel_event_callbacks_t *cbs,
                                                     void *user_ctx)
{
    assert(dpi_panel == (esp_lcd_panel_handle_t)&s_dpi_token && cbs);
    if (s_dsi_mock.reg_cb_err != ESP_OK) return s_dsi_mock.reg_cb_err;
    s_dsi_mock.done_cb = cbs->on_color_trans_done;
    s_dsi_mock.done_ctx = user_ctx;
    return ESP_OK;
}

esp_err_t esp_lcd_dpi_panel_enable_dma2d(esp_lcd_panel_handle_t dpi_panel)
{
    assert(dpi_panel == (esp_lcd_panel_handle_t)&s_dpi_token);
    if (s_dsi_mock.dma2d_err != ESP_OK) return s_dsi_mock.dma2d_err;
    s_dsi_mock.dma2d_enabled = true;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t panel)
{
    assert(panel == (esp_lcd_panel_handle_t)&s_dpi_token);
    if (s_dsi_mock.panel_init_err != ESP_OK) return s_dsi_mock.panel_init_err;
    s_dsi_mock.panel_inited = true;
    return ESP_OK;
}

esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t panel, int x_start, int y_start,
                                    int x_end, int y_end, const void *color_data)
{
    assert(panel == (esp_lcd_panel_handle_t)&s_dpi_token && s_dsi_mock.dpi_live == 1 && color_data);
    ++s_dsi_mock.draw_calls;
    s_dsi_mock.last_x0 = x_start;
    s_dsi_mock.last_y0 = y_start;
    s_dsi_mock.last_x1 = x_end;
    s_dsi_mock.last_y1 = y_end;
    const size_t pixels = (size_t)(x_end - x_start) * (size_t)(y_end - y_start);
    if (pixels <= 64u) memcpy(s_dsi_mock.captured_pixels, color_data, pixels * sizeof(uint16_t));
    if (s_dsi_mock.draw_err != ESP_OK) return s_dsi_mock.draw_err;
    if (s_dsi_mock.fire_done_on_draw && s_dsi_mock.done_cb) {
        esp_lcd_dpi_panel_event_data_t ev = {0};
        s_dsi_mock.done_cb(panel, &ev, s_dsi_mock.done_ctx);
    }
    return ESP_OK;
}

esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t panel)
{
    assert(panel == (esp_lcd_panel_handle_t)&s_dpi_token && s_dsi_mock.dpi_live > 0);
    if (s_dsi_mock.del_dpi_err != ESP_OK) return s_dsi_mock.del_dpi_err;
    --s_dsi_mock.dpi_live;
    s_dsi_mock.panel_inited = false;
    s_dsi_mock.done_cb = NULL;
    return ESP_OK;
}

/* ----------------------------------------------------- mock IDF I2C */

static int s_i2c_bus_token, s_i2c_dev_token;
static struct {
    atomic_int active_ops;
    atomic_bool hold_io;
    atomic_bool io_entered;
    bool ack_addr[128];
    esp_err_t probe_override;
    unsigned probe_calls;
    unsigned io_calls;
} s_i2c_mock;

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *bus_config, i2c_master_bus_handle_t *ret_bus_handle)
{
    assert(bus_config && ret_bus_handle);
    *ret_bus_handle = (i2c_master_bus_handle_t)&s_i2c_bus_token;
    return ESP_OK;
}

esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus_handle)
{
    assert(bus_handle == (i2c_master_bus_handle_t)&s_i2c_bus_token);
    return ESP_OK;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus_handle, const i2c_device_config_t *dev_config,
                                    i2c_master_dev_handle_t *ret_handle)
{
    assert(bus_handle == (i2c_master_bus_handle_t)&s_i2c_bus_token && dev_config && ret_handle);
    *ret_handle = (i2c_master_dev_handle_t)&s_i2c_dev_token;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t handle)
{
    assert(handle == (i2c_master_dev_handle_t)&s_i2c_dev_token);
    return ESP_OK;
}

static esp_err_t mock_i2c_txrx(void)
{
    assert(atomic_fetch_add(&s_i2c_mock.active_ops, 1) == 0);
    atomic_store(&s_i2c_mock.io_entered, true);
    while (atomic_load(&s_i2c_mock.hold_io)) xiaotai_delay_ms(1);
    ++s_i2c_mock.io_calls;
    atomic_fetch_sub(&s_i2c_mock.active_ops, 1);
    return ESP_OK;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t n, int timeout_ms)
{
    (void)dev; (void)tx; (void)n; (void)timeout_ms;
    return mock_i2c_txrx();
}

esp_err_t i2c_master_receive(i2c_master_dev_handle_t dev, uint8_t *rx, size_t m, int timeout_ms)
{
    (void)dev; (void)timeout_ms;
    if (rx && m) memset(rx, 0x5A, m);
    return mock_i2c_txrx();
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t n,
                                      uint8_t *rx, size_t m, int timeout_ms)
{
    (void)dev; (void)tx; (void)n; (void)timeout_ms;
    if (rx && m) memset(rx, 0xA5, m);
    return mock_i2c_txrx();
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus_handle, uint16_t address, int xfer_timeout_ms)
{
    assert(bus_handle == (i2c_master_bus_handle_t)&s_i2c_bus_token);
    assert(address < 128 && xfer_timeout_ms >= 0);
    /* Must NEVER overlap with an in-flight I2C transfer on the same bus. */
    assert(atomic_fetch_add(&s_i2c_mock.active_ops, 1) == 0);
    ++s_i2c_mock.probe_calls;
    esp_err_t rc = s_i2c_mock.probe_override != ESP_OK
                       ? s_i2c_mock.probe_override
                       : (s_i2c_mock.ack_addr[address] ? ESP_OK : ESP_ERR_NOT_FOUND);
    atomic_fetch_sub(&s_i2c_mock.active_ops, 1);
    return rc;
}

/* ----------------------------------------------------- I2C probe tests */

static void *inflight_io_worker(void *arg)
{
    xiaotai_i2c_t *bus = (xiaotai_i2c_t *)arg;
    const xiaotai_i2c_ops_t *ops = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    uint8_t tx = 0x10, rx = 0;
    assert(ops->transfer(bus, 0x18, &tx, 1, &rx, 1, 1000) == XIAOTAI_OK);
    return NULL;
}

static void test_i2c_probe(void)
{
    memset(&s_i2c_mock, 0, sizeof(s_i2c_mock));
    assert(bus_route_i2c(1, 7, 8, BUS_I2C_SINGLE_MASTER) == XIAOTAI_OK);
    const xiaotai_i2c_ops_t *i2c = xiaotai_chip_query(XIAOTAI_CHIP_I2C)->ops;
    xiaotai_i2c_t *bus = NULL;
    assert(i2c->open(1, 400000, &bus) == XIAOTAI_OK && bus != NULL);

    /* Argument checks */
    uint8_t found = 0xFF;
    assert(bus_i2c_probe(NULL, 0x5D, 50) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_i2c_probe(bus, 0x07, 50) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_i2c_probe(bus, 0x78, 50) == XIAOTAI_ERR_INVALID_ARG);
    const uint8_t gt911_addrs[] = {0x5D, 0x14};
    assert(bus_i2c_probe_first(bus, NULL, 2, 50, &found) == XIAOTAI_ERR_INVALID_ARG && found == 0xFF);
    assert(bus_i2c_probe_first(bus, gt911_addrs, 0, 50, &found) == XIAOTAI_ERR_INVALID_ARG);
    assert(bus_i2c_probe_first(bus, gt911_addrs, 2, 50, NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* GT911 fallback 0x5D -> 0x14 */
    s_i2c_mock.ack_addr[0x14] = true;
    assert(bus_i2c_probe(bus, 0x5D, 50) == XIAOTAI_ERR_NOT_FOUND);
    assert(bus_i2c_probe(bus, 0x14, 50) == XIAOTAI_OK);
    assert(bus_i2c_probe_first(bus, gt911_addrs, 2, 100, &found) == XIAOTAI_OK && found == 0x14);

    /* ES7210 scan 0x40..0x43 */
    const uint8_t es7210_addrs[] = {0x40, 0x41, 0x42, 0x43};
    found = 0xFF;
    assert(bus_i2c_probe_first(bus, es7210_addrs, 4, 100, &found) == XIAOTAI_ERR_NOT_FOUND && found == 0xFF);
    s_i2c_mock.ack_addr[0x42] = true;
    assert(bus_i2c_probe_first(bus, es7210_addrs, 4, 100, &found) == XIAOTAI_OK && found == 0x42);

    /* Timeout propagation */
    s_i2c_mock.probe_override = ESP_ERR_TIMEOUT;
    assert(bus_i2c_probe(bus, 0x42, 20) == XIAOTAI_ERR_TIMEOUT);
    s_i2c_mock.probe_override = ESP_OK;

    /* Concurrency lock: probe must wait/timeout instead of colliding with an in-flight I2C transfer */
    atomic_store(&s_i2c_mock.hold_io, true);
    atomic_store(&s_i2c_mock.io_entered, false);
    pthread_t th;
    assert(pthread_create(&th, NULL, inflight_io_worker, bus) == 0);
    while (!atomic_load(&s_i2c_mock.io_entered)) xiaotai_delay_ms(1);
    assert(bus_i2c_probe(bus, 0x14, 5) == XIAOTAI_ERR_TIMEOUT);
    atomic_store(&s_i2c_mock.hold_io, false);
    assert(pthread_join(th, NULL) == 0);
    assert(bus_i2c_probe(bus, 0x14, 100) == XIAOTAI_OK);

    assert(i2c->close(bus) == XIAOTAI_OK);
}

#ifndef XIAOTAI_TEST_NO_MIPI_DSI
static void test_dsi_and_ldo3(void)
{
    memset(&s_dsi_mock, 0, sizeof(s_dsi_mock));
    s_dsi_mock.fire_done_on_draw = true;

    const xiaotai_chip_cap_t *dsi_cap = xiaotai_chip_query(XIAOTAI_CHIP_DSI);
    const xiaotai_chip_cap_t *disp_cap = xiaotai_chip_query(XIAOTAI_CHIP_DISPLAY);
    assert(dsi_cap && dsi_cap->id == XIAOTAI_CHIP_DSI && dsi_cap->major == 1 && dsi_cap->limit >= 16);
    assert(disp_cap && disp_cap->id == XIAOTAI_CHIP_DISPLAY && disp_cap->major == 1);
    assert((disp_cap->features & (XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION)) ==
           (XIAOTAI_DISPLAY_FULL | XIAOTAI_DISPLAY_REGION));

    const xiaotai_dsi_ops_t *dsi = (const xiaotai_dsi_ops_t *)dsi_cap->ops;
    const xiaotai_display_ops_t *disp = (const xiaotai_display_ops_t *)disp_cap->ops;
    assert(dsi && dsi->open && dsi->write_dcs && dsi->close);
    assert(disp && disp->open && disp->submit && disp->wait && disp->cancel && disp->close);

    /* Unrouted endpoint fails cleanly */
    xiaotai_dsi_t *h = (xiaotai_dsi_t *)0x1234;
    assert(dsi->open(0, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(dsi->open(0, &h) == XIAOTAI_ERR_NOT_FOUND && h == (xiaotai_dsi_t *)0x1234);

    /* Invalid routes rejected */
    bus_dsi_route_t route = {
        .bus_id = 0, .lanes = 2, .lane_mbps = 500, .ldo_channel = 3, .ldo_mv = 2500,
        .pixel_clock_hz = 30000000, .h_size = 480, .v_size = 800,
        .hsync = 12, .hbp = 42, .hfp = 42, .vsync = 8, .vbp = 2, .vfp = 60, .buffers = 2,
    };
    route.lanes = 3;
    assert(bus_route_dsi(0, &route) == XIAOTAI_ERR_INVALID_ARG);
    route.lanes = 2;
    route.ldo_mv = 0; /* ldo_channel set without voltage */
    assert(bus_route_dsi(0, &route) == XIAOTAI_ERR_INVALID_ARG);
    route.ldo_mv = 2500;
    assert(bus_route_dsi(0, &route) == XIAOTAI_OK);

    /* Rollback on partial failure: LDO3 must NEVER leak if new_dsi_bus or new_panel_io_dbi fails */
    s_dsi_mock.new_bus_err = ESP_ERR_NO_MEM;
    h = (xiaotai_dsi_t *)0x5678;
    assert(dsi->open(0, &h) == XIAOTAI_ERR_NO_MEM && h == (xiaotai_dsi_t *)0x5678);
    assert(s_dsi_mock.ldo_live == 0 && s_dsi_mock.bus_live == 0 && s_dsi_mock.io_live == 0);
    s_dsi_mock.new_bus_err = ESP_OK;

    s_dsi_mock.new_io_err = ESP_FAIL;
    assert(dsi->open(0, &h) == XIAOTAI_FAIL && h == (xiaotai_dsi_t *)0x5678);
    assert(s_dsi_mock.ldo_live == 0 && s_dsi_mock.bus_live == 0 && s_dsi_mock.io_live == 0);
    s_dsi_mock.new_io_err = ESP_OK;

    /* Normal open acquires LDO3 2500 mV + 2-lane 500 Mbps DSI bus + DBI IO */
    assert(dsi->open(0, &h) == XIAOTAI_OK && h != NULL);
    assert(s_dsi_mock.ldo_live == 1 && s_dsi_mock.last_ldo_chan == 3 && s_dsi_mock.last_ldo_mv == 2500);
    assert(s_dsi_mock.bus_live == 1 && s_dsi_mock.last_lanes == 2 && s_dsi_mock.last_lane_mbps == 500.0f);
    assert(s_dsi_mock.io_live == 1);

    /* Second open returns BUSY and leaves output untouched */
    xiaotai_dsi_t *dup = (xiaotai_dsi_t *)0x9999;
    assert(dsi->open(0, &dup) == XIAOTAI_ERR_BUSY && dup == (xiaotai_dsi_t *)0x9999);

    /* DCS command validation & transmission */
    const uint8_t params[] = {0x77, 0x01, 0x00, 0x00, 0x13};
    assert(dsi->write_dcs(NULL, 0x11, NULL, 0, 100) == XIAOTAI_ERR_INVALID_ARG);
    assert(dsi->write_dcs(h, 0xFF, NULL, 5, 100) == XIAOTAI_ERR_INVALID_ARG);
    assert(dsi->write_dcs(h, 0xFF, params, dsi_cap->limit + 1u, 100) == XIAOTAI_ERR_INVALID_SIZE);
    assert(dsi->write_dcs(h, 0xFF, params, sizeof(params), 100) == XIAOTAI_OK);
    assert(s_dsi_mock.last_cmd == 0xFF && s_dsi_mock.last_param_len == 5 &&
           memcmp(s_dsi_mock.last_params, params, 5) == 0);
    assert(dsi->write_dcs(h, 0x11, NULL, 0, 100) == XIAOTAI_OK);
    assert(s_dsi_mock.last_cmd == 0x11 && s_dsi_mock.last_param_len == 0);

    /* Open DPI display stream bound to same endpoint */
    xiaotai_stream_config_t scfg = {
        .struct_size = sizeof(scfg), .endpoint = 0, .mode = XIAOTAI_DISPLAY_REGION,
        .format = XIAOTAI_FORMAT_RGB565LE, .width = 480, .height = 800,
    };
    xiaotai_stream_t *stream = NULL;
    uint32_t align = 0;
    assert(disp->open(&scfg, &stream, &align) == XIAOTAI_OK && stream != NULL && align == 4u);
    assert(s_dsi_mock.dpi_live == 1 && s_dsi_mock.last_h == 480 && s_dsi_mock.last_v == 800 &&
           s_dsi_mock.last_fbs == 2 && s_dsi_mock.dma2d_enabled && s_dsi_mock.panel_inited);

    /* DSI control cannot close while display stream is scanning */
    assert(dsi->close(h) == XIAOTAI_ERR_BUSY);

    /* Submit REGION rectangle & wait */
    uint16_t pixels[4] = {0xF800, 0x07E0, 0x001F, 0xFFFF};
    xiaotai_buffer_t buf = {
        .struct_size = sizeof(buf), .capacity = sizeof(pixels), .bytes = sizeof(pixels),
        .stride = 4, .x = 10, .y = 20, .width = 2, .height = 2,
    };
    xiaotai_job_t *job = NULL;
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    assert(s_dsi_mock.last_x0 == 10 && s_dsi_mock.last_y0 == 20 && s_dsi_mock.last_x1 == 12 && s_dsi_mock.last_y1 == 22);
    assert(memcmp(s_dsi_mock.captured_pixels, pixels, sizeof(pixels)) == 0);
    xiaotai_err_t res = XIAOTAI_FAIL;
    uint32_t produced = 99;
    assert(disp->wait(job, 100, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 0);

    /* Strided submit (zero heap allocation, row-by-row copy) and cancel path */
    uint16_t strided[8] = {0x1111, 0x2222, 0xDEAD, 0xBEEF, 0x3333, 0x4444, 0xDEAD, 0xBEEF};
    xiaotai_buffer_t sbuf = {
        .struct_size = sizeof(sbuf), .capacity = sizeof(strided), .bytes = sizeof(strided),
        .stride = 8, .x = 4, .y = 6, .width = 2, .height = 2,
    };
    assert(disp->submit(stream, (const uint8_t *)strided, &sbuf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    assert(disp->cancel(job, 100) == XIAOTAI_OK);

    /* Out-of-bounds rejected before closing */
    buf.x = 479;
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_ARG);
    buf.x = 10;

    /* Close while job outstanding returns BUSY and stops further admission */
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_OK && job != NULL);
    assert(disp->close(stream, 100) == XIAOTAI_ERR_BUSY);
    assert(disp->wait(job, 100, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 0);
    assert(disp->submit(stream, (const uint8_t *)pixels, &buf, NULL, NULL, 0, &job) == XIAOTAI_ERR_INVALID_STATE);

    /* Close stream first, then DSI control (releases LDO3 cleanly) */
    assert(disp->close(stream, 100) == XIAOTAI_OK);
    assert(s_dsi_mock.dpi_live == 0);
    assert(dsi->close(h) == XIAOTAI_OK);
    assert(s_dsi_mock.io_live == 0 && s_dsi_mock.bus_live == 0 && s_dsi_mock.ldo_live == 0);
    assert(s_dsi_mock.ldo_acquires == s_dsi_mock.ldo_releases);
}
#else
static void test_non_dsi_target(void)
{
    assert(xiaotai_chip_query(XIAOTAI_CHIP_DSI) == NULL);
    assert(xiaotai_chip_query(XIAOTAI_CHIP_DISPLAY) == NULL);
}
#endif

int main(void)
{
    test_i2c_probe();
#ifndef XIAOTAI_TEST_NO_MIPI_DSI
    test_dsi_and_ldo3();
    puts("port_dsi_idf: ok");
#else
    test_non_dsi_target();
    puts("port_dsi_idf_disabled: ok");
#endif
    return 0;
}
