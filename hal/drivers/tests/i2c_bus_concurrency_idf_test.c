// SPDX-License-Identifier: MIT
/* Host concurrency and serialization regression test for shared ESP-IDF I2C
 * buses (the board table generated for boards/lckfb/szpi-esp32s3 +
 * hal/adapters/gpio_expander_pca9557.c + hal/drivers/esp-idf/i2c_bus.c +
 * display_spi_lcd.c + audio_es8311.c).
 *
 * Models ESP-IDF v6.1.1 i2c_master.c:1216 where i2c_master_bus_rm_device()
 * rejects deletion with ESP_ERR_INVALID_STATE ("Wrong I2C status") whenever
 * any transfer is in flight on the same bus. Verifies:
 * 1. PCA9557 switches reuse the device handle taken when the expander opened
 *    (add_device == 1, rm_device == 0 across repeated switches).
 * 2. Concurrent FT6X36 touch polling, PCA9557 expander toggling, ES8311/ES7210
 *    codec open/control/close (rm_device), and bus probing on I2C0 never
 *    overlap and produce zero Wrong I2C status errors and zero deadlocks.
 * 3. Independent I2C buses serialize per-bus without cross-bus interference,
 *    covering the ES8311-only esp_codec_dev path used by other 3.0 boards.
 * 4. i2c_master_bus_rm_device() failures are logged and surfaced, never
 *    silently swallowed. */
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/i2s_std.h"
#include "driver/i2s_tdm.h"
#include "driver/ledc.h"
#include "driver/spi_master.h"
#include "es7210_adc.h"
#include "es8311_codec.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_lcd_panel_dev.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_st7789.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "i2c_bus_esp.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/drivers/audio_es8311.h"
#include "xiaotai/drivers/button_gpio.h"
#include "xiaotai/drivers/camera_dvp.h"
#include "xiaotai/drivers/i2c_bus.h"
#include "xiaotai/drivers/network_wifi.h"
#include "xiaotai/port/mem.h"

/* ---------------- simulated ESP-IDF v6.1.1 I2C master ---------------- */

typedef struct {
    int port;
    esp_err_t probe_error;
    atomic_int active_calls;
    atomic_int in_flight_ops;
    atomic_int concurrent_bus_overlap;
    atomic_int wrong_status_errors;
    atomic_int total_ops;
    atomic_int fail_next_rm;
    atomic_bool force_rm_fail;
    atomic_uint add_count[128];
    atomic_uint rm_count[128];
} fake_i2c_bus_t;

typedef struct {
    fake_i2c_bus_t *bus;
    uint16_t address;
    uint32_t hz;
} fake_i2c_dev_t;

static fake_i2c_bus_t *s_buses[4];
static atomic_uint s_esp_error_logs = 0;

void test_esp_log_error_note(const char *tag)
{
    (void)tag;
    atomic_fetch_add(&s_esp_error_logs, 1u);
}

static void tiny_pause_us(unsigned us)
{
    struct timespec ts = {.tv_sec = 0, .tv_nsec = (long)us * 1000L};
    nanosleep(&ts, NULL);
}

esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *config, i2c_master_bus_handle_t *out)
{
    assert(config && out && config->i2c_port >= 0 && config->i2c_port < 4);
    fake_i2c_bus_t *bus = calloc(1, sizeof(*bus));
    assert(bus);
    bus->port = config->i2c_port;
    s_buses[config->i2c_port] = bus;
    *out = bus;
    return ESP_OK;
}

static void bus_enter(fake_i2c_bus_t *bus, bool is_transfer)
{
    if (atomic_fetch_add(&bus->active_calls, 1) > 0) {
        atomic_fetch_add(&bus->concurrent_bus_overlap, 1);
    }
    if (is_transfer) {
        atomic_fetch_add(&bus->in_flight_ops, 1);
    }
    atomic_fetch_add(&bus->total_ops, 1);
}

static void bus_leave(fake_i2c_bus_t *bus, bool is_transfer)
{
    if (is_transfer) {
        atomic_fetch_sub(&bus->in_flight_ops, 1);
    }
    atomic_fetch_sub(&bus->active_calls, 1);
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t handle, uint16_t address, int timeout_ms)
{
    (void)timeout_ms;
    fake_i2c_bus_t *bus = handle;
    assert(bus && address < 128);
    bus_enter(bus, true);
    tiny_pause_us(40);
    bus_leave(bus, true);
    if (bus->probe_error != ESP_OK) return bus->probe_error;
    return (address == 0x18 || address == 0x19 || address == 0x38 || address == 0x41)
               ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t handle, const i2c_device_config_t *config,
                                    i2c_master_dev_handle_t *out)
{
    fake_i2c_bus_t *bus = handle;
    assert(bus && config && out && config->device_address < 128 && config->scl_speed_hz > 0);
    bus_enter(bus, false);
    atomic_fetch_add(&bus->add_count[config->device_address], 1u);
    fake_i2c_dev_t *dev = calloc(1, sizeof(*dev));
    assert(dev);
    dev->bus = bus;
    dev->address = config->device_address;
    dev->hz = config->scl_speed_hz;
    tiny_pause_us(20);
    bus_leave(bus, false);
    *out = dev;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t handle)
{
    fake_i2c_dev_t *dev = handle;
    assert(dev && dev->bus);
    fake_i2c_bus_t *bus = dev->bus;
    /* Faithful ESP-IDF v6.1.1 i2c_master.c:1216 check BEFORE internal lock. */
    if (atomic_load(&bus->in_flight_ops) > 0) {
        atomic_fetch_add(&bus->wrong_status_errors, 1);
        return ESP_ERR_INVALID_STATE;
    }
    bus_enter(bus, false);
    tiny_pause_us(20);
    if (atomic_load(&bus->in_flight_ops) > 0) {
        atomic_fetch_add(&bus->wrong_status_errors, 1);
        bus_leave(bus, false);
        return ESP_ERR_INVALID_STATE;
    }
    if (atomic_load(&bus->force_rm_fail) || atomic_exchange(&bus->fail_next_rm, 0) != 0) {
        bus_leave(bus, false);
        /* Faithful ESP-IDF v6.1.1 i2c_master.c:1216: on failure the device is
         * neither unlinked nor freed; the caller/bus must retain and retry. */
        return ESP_ERR_INVALID_STATE;
    }
    atomic_fetch_add(&bus->rm_count[dev->address], 1u);
    bus_leave(bus, false);
    free(dev);
    return ESP_OK;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t handle, const uint8_t *tx, size_t tx_size, int timeout_ms)
{
    (void)tx;
    (void)tx_size;
    (void)timeout_ms;
    fake_i2c_dev_t *dev = handle;
    assert(dev && dev->bus);
    bus_enter(dev->bus, true);
    tiny_pause_us(50);
    bus_leave(dev->bus, true);
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t handle, const uint8_t *tx, size_t tx_size,
                                      uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)tx;
    (void)tx_size;
    (void)timeout_ms;
    fake_i2c_dev_t *dev = handle;
    assert(dev && dev->bus && rx && rx_size > 0);
    bus_enter(dev->bus, true);
    tiny_pause_us(50);
    memset(rx, 0, rx_size);
    bus_leave(dev->bus, true);
    return ESP_OK;
}

/* ---------------- faithful esp_codec_dev simulator ---------------- */

typedef struct {
    audio_codec_ctrl_if_t base;
    i2c_master_dev_handle_t dev;
    uint8_t port;
    uint8_t addr;
    bool is_open;
} sim_unlocked_i2c_ctrl_t;

static bool sim_ctrl_is_open(const audio_codec_ctrl_if_t *h)
{
    return h && ((const sim_unlocked_i2c_ctrl_t *)h)->is_open;
}

static int sim_ctrl_read_reg(const audio_codec_ctrl_if_t *h, int reg, int reg_len, void *data, int data_len)
{
    const sim_unlocked_i2c_ctrl_t *c = (const sim_unlocked_i2c_ctrl_t *)h;
    uint8_t r = (uint8_t)reg;
    (void)reg_len;
    return i2c_master_transmit_receive(c->dev, &r, 1, data, (size_t)data_len, 100) == ESP_OK
               ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_READ_FAIL;
}

static int sim_ctrl_write_reg(const audio_codec_ctrl_if_t *h, int reg, int reg_len, void *data, int data_len)
{
    const sim_unlocked_i2c_ctrl_t *c = (const sim_unlocked_i2c_ctrl_t *)h;
    uint8_t buf[4] = {(uint8_t)reg, 0, 0, 0};
    (void)reg_len;
    if (data && data_len > 0 && data_len <= 3) memcpy(buf + 1, data, (size_t)data_len);
    return i2c_master_transmit(c->dev, buf, (size_t)(1 + data_len), 100) == ESP_OK
               ? ESP_CODEC_DEV_OK : ESP_CODEC_DEV_WRITE_FAIL;
}

static int sim_ctrl_get_info(const audio_codec_ctrl_if_t *h, audio_codec_ctrl_info_t *info)
{
    const sim_unlocked_i2c_ctrl_t *c = (const sim_unlocked_i2c_ctrl_t *)h;
    info->type = AUDIO_CODEC_CTRL_I2C;
    info->i2c.addr = c->addr;
    info->i2c.port = c->port;
    return ESP_CODEC_DEV_OK;
}

static int sim_ctrl_close(const audio_codec_ctrl_if_t *h)
{
    sim_unlocked_i2c_ctrl_t *c = (sim_unlocked_i2c_ctrl_t *)h;
    if (c->dev) {
        /* Matches Espressif audio_codec_ctrl_i2c.c:206 ignoring rm error. */
        (void)i2c_master_bus_rm_device(c->dev);
        c->dev = NULL;
    }
    c->is_open = false;
    return ESP_CODEC_DEV_OK;
}

const audio_codec_ctrl_if_t *audio_codec_new_i2c_ctrl(audio_codec_i2c_cfg_t *cfg)
{
    sim_unlocked_i2c_ctrl_t *c = calloc(1, sizeof(*c));
    assert(c);
    const i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = (uint16_t)(cfg->addr >> 1),
        .scl_speed_hz = (uint32_t)(cfg->clock_speed_hz ? cfg->clock_speed_hz : 100000),
    };
    if (i2c_master_bus_add_device(cfg->bus_handle, &dev_cfg, &c->dev) != ESP_OK) {
        free(c);
        return NULL;
    }
    c->port = cfg->port;
    c->addr = cfg->addr;
    c->is_open = true;
    c->base.is_open = sim_ctrl_is_open;
    c->base.read_reg = sim_ctrl_read_reg;
    c->base.write_reg = sim_ctrl_write_reg;
    c->base.get_info = sim_ctrl_get_info;
    c->base.close = sim_ctrl_close;
    return &c->base;
}

typedef struct {
    audio_codec_if_t base;
    const audio_codec_ctrl_if_t *ctrl;
} sim_codec_t;

static int sim_codec_rw(const audio_codec_if_t *h, uint8_t reg, uint8_t val)
{
    const sim_codec_t *c = (const sim_codec_t *)h;
    uint8_t cur = 0;
    int rc = c->ctrl->read_reg(c->ctrl, reg, 1, &cur, 1);
    if (rc != ESP_CODEC_DEV_OK) return rc;
    return c->ctrl->write_reg(c->ctrl, reg, 1, &val, 1);
}

static int sim_codec_mute(const audio_codec_if_t *h, bool mute) { return sim_codec_rw(h, 0x31, mute ? 0x60 : 0x00); }
static int sim_codec_enable(const audio_codec_if_t *h, bool en) { return sim_codec_rw(h, 0x00, en ? 0x80 : 0x00); }
static int sim_codec_set_fs(const audio_codec_if_t *h, esp_codec_dev_sample_info_t *fs)
{
    (void)fs;
    return sim_codec_rw(h, 0x01, 0x3f);
}
static int sim_codec_set_mic_gain(const audio_codec_if_t *h, int ch, float db)
{
    (void)ch;
    return sim_codec_rw(h, 0x43, (uint8_t)db);
}
static int sim_codec_set_vol(const audio_codec_if_t *h, float db)
{
    return sim_codec_rw(h, 0x32, (uint8_t)(db < 0 ? 0 : 0xbf));
}
static int sim_codec_close(const audio_codec_if_t *h) { return sim_codec_rw(h, 0x00, 0x1f); }

static const audio_codec_if_t *make_sim_codec(const audio_codec_ctrl_if_t *ctrl)
{
    assert(ctrl && ctrl->is_open && ctrl->is_open(ctrl));
    if (ctrl->get_info) {
        audio_codec_ctrl_info_t info = {0};
        assert(ctrl->get_info(ctrl, &info) == ESP_CODEC_DEV_OK);
        assert(info.type == AUDIO_CODEC_CTRL_I2C);
    }
    sim_codec_t *c = calloc(1, sizeof(*c));
    assert(c);
    c->ctrl = ctrl;
    c->base.mute = sim_codec_mute;
    c->base.enable = sim_codec_enable;
    c->base.set_fs = sim_codec_set_fs;
    c->base.set_mic_channel_gain = sim_codec_set_mic_gain;
    c->base.set_vol = sim_codec_set_vol;
    c->base.close = sim_codec_close;
    /* Real es8311_codec_new / es7210_codec_new write init registers on open. */
    assert(sim_codec_rw(&c->base, 0x00, 0x80) == ESP_CODEC_DEV_OK);
    return &c->base;
}

const audio_codec_if_t *es8311_codec_new(es8311_codec_cfg_t *cfg) { return make_sim_codec(cfg->ctrl_if); }
const audio_codec_if_t *es7210_codec_new(es7210_codec_cfg_t *cfg) { return make_sim_codec(cfg->ctrl_if); }
const audio_codec_data_if_t *audio_codec_new_i2s_data(audio_codec_i2s_cfg_t *cfg) { (void)cfg; return calloc(1, 8); }
const audio_codec_gpio_if_t *audio_codec_new_gpio(void) { return calloc(1, 8); }

int audio_codec_delete_codec_if(const audio_codec_if_t *h)
{
    if (!h) return ESP_CODEC_DEV_INVALID_ARG;
    int rc = h->close ? h->close(h) : ESP_CODEC_DEV_OK;
    free((void *)h);
    return rc;
}

int audio_codec_delete_ctrl_if(const audio_codec_ctrl_if_t *h)
{
    if (!h) return ESP_CODEC_DEV_INVALID_ARG;
    int rc = h->close ? h->close(h) : ESP_CODEC_DEV_OK;
    free((void *)h);
    return rc;
}

int audio_codec_delete_data_if(const audio_codec_data_if_t *h) { free((void *)h); return ESP_CODEC_DEV_OK; }
int audio_codec_delete_gpio_if(const audio_codec_gpio_if_t *h) { free((void *)h); return ESP_CODEC_DEV_OK; }

typedef struct {
    const audio_codec_if_t *codec;
} sim_codec_dev_t;

esp_codec_dev_handle_t esp_codec_dev_new(esp_codec_dev_cfg_t *cfg)
{
    sim_codec_dev_t *d = calloc(1, sizeof(*d));
    assert(d);
    d->codec = cfg->codec_if;
    return d;
}

void esp_codec_dev_delete(esp_codec_dev_handle_t dev) { free(dev); }

int esp_codec_dev_open(esp_codec_dev_handle_t dev, esp_codec_dev_sample_info_t *fs)
{
    sim_codec_dev_t *d = dev;
    int rc = d->codec->set_fs(d->codec, fs);
    if (rc == ESP_CODEC_DEV_OK) rc = d->codec->enable(d->codec, true);
    return rc;
}

int esp_codec_dev_close(esp_codec_dev_handle_t dev)
{
    sim_codec_dev_t *d = dev;
    return d->codec->enable(d->codec, false);
}

int esp_codec_dev_set_in_gain(esp_codec_dev_handle_t dev, float gain)
{
    sim_codec_dev_t *d = dev;
    return d->codec->set_mic_channel_gain(d->codec, 1, gain);
}

int esp_codec_dev_set_out_vol(esp_codec_dev_handle_t dev, int vol)
{
    sim_codec_dev_t *d = dev;
    return d->codec->set_vol(d->codec, (float)vol);
}

int esp_codec_dev_set_out_mute(esp_codec_dev_handle_t dev, bool mute)
{
    sim_codec_dev_t *d = dev;
    return d->codec->mute(d->codec, mute);
}

/* ---------------- minimal board / peripheral stubs ---------------- */

typedef xiaotai_err_t (*board_power_fn_t)(void *ctx, bool on);
static board_power_fn_t s_cam_power_fn;
static void *s_cam_power_ctx;
static xiaotai_i2c_bus_t *s_board_i2c;

void vTaskDelay(unsigned ticks) { (void)ticks; sched_yield(); }
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return (SemaphoreHandle_t)(uintptr_t)0x1001u; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t sem, unsigned ticks) { (void)sem; (void)ticks; return pdTRUE; }
BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t sem, BaseType_t *woken)
{
    (void)sem;
    if (woken) *woken = pdFALSE;
    return pdTRUE;
}

esp_err_t gpio_config(const gpio_config_t *config) { (void)config; return ESP_OK; }
esp_err_t gpio_set_level(int pin, uint32_t level) { (void)pin; (void)level; return ESP_OK; }
esp_err_t ledc_timer_config(const ledc_timer_config_t *config) { (void)config; return ESP_OK; }
esp_err_t ledc_channel_config(const ledc_channel_config_t *config) { (void)config; return ESP_OK; }
esp_err_t ledc_set_duty(int m, int c, uint32_t d) { (void)m; (void)c; (void)d; return ESP_OK; }
esp_err_t ledc_update_duty(int m, int c) { (void)m; (void)c; return ESP_OK; }
esp_err_t ledc_stop(int m, int c, uint32_t l) { (void)m; (void)c; (void)l; return ESP_OK; }
esp_err_t spi_bus_initialize(int h, const spi_bus_config_t *c, int d) { (void)h; (void)c; (void)d; return ESP_OK; }
esp_err_t spi_bus_free(int h) { (void)h; return ESP_OK; }
esp_err_t esp_lcd_new_panel_io_spi(esp_lcd_spi_bus_handle_t b, const esp_lcd_panel_io_spi_config_t *c,
                                   esp_lcd_panel_io_handle_t *o)
{
    (void)b; (void)c; *o = (esp_lcd_panel_io_handle_t)(uintptr_t)0x2001u; return ESP_OK;
}
esp_err_t esp_lcd_panel_io_del(esp_lcd_panel_io_handle_t io) { (void)io; return ESP_OK; }
esp_err_t esp_lcd_new_panel_st7789(const esp_lcd_panel_io_handle_t io, const esp_lcd_panel_dev_config_t *c,
                                   esp_lcd_panel_handle_t *p)
{
    (void)io; (void)c; *p = (esp_lcd_panel_handle_t)(uintptr_t)0x3001u; return ESP_OK;
}
esp_err_t esp_lcd_panel_del(esp_lcd_panel_handle_t p) { (void)p; return ESP_OK; }
esp_err_t esp_lcd_panel_reset(esp_lcd_panel_handle_t p) { (void)p; return ESP_OK; }
esp_err_t esp_lcd_panel_init(esp_lcd_panel_handle_t p) { (void)p; return ESP_OK; }
esp_err_t esp_lcd_panel_invert_color(esp_lcd_panel_handle_t p, bool i) { (void)p; (void)i; return ESP_OK; }
esp_err_t esp_lcd_panel_swap_xy(esp_lcd_panel_handle_t p, bool s) { (void)p; (void)s; return ESP_OK; }
esp_err_t esp_lcd_panel_mirror(esp_lcd_panel_handle_t p, bool x, bool y) { (void)p; (void)x; (void)y; return ESP_OK; }
esp_err_t esp_lcd_panel_disp_on_off(esp_lcd_panel_handle_t p, bool o) { (void)p; (void)o; return ESP_OK; }
esp_err_t esp_lcd_panel_draw_bitmap(esp_lcd_panel_handle_t p, int x0, int y0, int x1, int y1, const void *c)
{
    (void)p; (void)x0; (void)y0; (void)x1; (void)y1; (void)c; return ESP_OK;
}
esp_err_t i2s_new_channel(const i2s_chan_config_t *cfg, i2s_chan_handle_t *tx, i2s_chan_handle_t *rx)
{
    (void)cfg;
    *(tx ? tx : rx) = calloc(1, 8);
    return ESP_OK;
}
esp_err_t i2s_del_channel(i2s_chan_handle_t ch) { free(ch); return ESP_OK; }

xiaotai_err_t xiaotai_button_gpio_create(const xiaotai_button_gpio_config_t *c, const xiaotai_input_t **o)
{
    static const xiaotai_input_t s = {0};
    (void)c; *o = &s; return XIAOTAI_OK;
}
void xiaotai_button_gpio_report(const xiaotai_input_t *i, xiaotai_hal_write_fn_t w, void *c)
{
    (void)i; (void)w; (void)c;
}
xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *c, const xiaotai_camera_t **o)
{
    static const xiaotai_camera_t s = {0};
    s_board_i2c = c->sccb;
    s_cam_power_fn = c->power;
    s_cam_power_ctx = c->power_ctx;
    *o = &s;
    return XIAOTAI_OK;
}
void xiaotai_camera_dvp_report(const xiaotai_camera_t *c, xiaotai_hal_write_fn_t w, void *x)
{
    (void)c; (void)w; (void)x;
}
xiaotai_err_t xiaotai_network_wifi_create(const xiaotai_network_wifi_config_t *c, const xiaotai_network_t **o)
{
    static const xiaotai_network_t s = {0};
    (void)c; *o = &s; return XIAOTAI_OK;
}
void xiaotai_network_wifi_report(const xiaotai_network_t *n, xiaotai_hal_write_fn_t w, void *x)
{
    (void)n; (void)w; (void)x;
}

/* ---------------- worker threads for stress tests ---------------- */

typedef struct {
    const xiaotai_display_t *display;
    const xiaotai_audio_input_t *mic;
    const xiaotai_audio_output_t *speaker;
    xiaotai_i2c_bus_t *bus;
    atomic_bool stop;
    atomic_bool display_busy;
    atomic_uint touch_iters;
    atomic_uint pca_iters;
    atomic_uint audio_iters;
    atomic_uint probe_iters;
    atomic_uint failures;
} stress_ctx_t;

static void *touch_worker(void *arg)
{
    stress_ctx_t *ctx = arg;
    while (!atomic_load(&ctx->stop)) {
        if (!atomic_exchange(&ctx->display_busy, true)) {
            xiaotai_touch_point_t pt = {0};
            size_t count = 0;
            if (ctx->display->read_touch(ctx->display->self, &pt, 1, &count) != XIAOTAI_OK) {
                atomic_fetch_add(&ctx->failures, 1u);
            }
            atomic_store(&ctx->display_busy, false);
            atomic_fetch_add(&ctx->touch_iters, 1u);
        }
        sched_yield();
    }
    return NULL;
}

static void *pca_worker(void *arg)
{
    stress_ctx_t *ctx = arg;
    bool on = false;
    while (!atomic_load(&ctx->stop)) {
        on = !on;
        if (s_cam_power_fn(s_cam_power_ctx, on) != XIAOTAI_OK) {
            atomic_fetch_add(&ctx->failures, 1u);
        }
        atomic_fetch_add(&ctx->pca_iters, 1u);
        sched_yield();
    }
    return NULL;
}

static void *probe_worker(void *arg)
{
    stress_ctx_t *ctx = arg;
    while (!atomic_load(&ctx->stop)) {
        if (xiaotai_i2c_bus_probe(ctx->bus, 0x38) != XIAOTAI_OK) {
            atomic_fetch_add(&ctx->failures, 1u);
        }
        atomic_fetch_add(&ctx->probe_iters, 1u);
        sched_yield();
    }
    return NULL;
}

static void *audio_worker(void *arg)
{
    stress_ctx_t *ctx = arg;
    for (unsigned i = 0; i < 40; ++i) {
        if (ctx->mic->open(ctx->mic->self) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->open(ctx->speaker->self) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->set_enabled(ctx->speaker->self, true) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->set_volume(ctx->speaker->self, 70) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->set_muted(ctx->speaker->self, false) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->mic->set_gain_db(ctx->mic->self, 24) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->speaker->close(ctx->speaker->self) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        if (ctx->mic->close(ctx->mic->self) != XIAOTAI_OK) atomic_fetch_add(&ctx->failures, 1u);
        atomic_fetch_add(&ctx->audio_iters, 1u);
    }
    return NULL;
}

static void capture_report(void *ctx, const char *line)
{
    char *dst = ctx;
    snprintf(dst, 256, "%s", line);
}

int main(void)
{
    const xiaotai_board_ops_t *board = xiaotai_board_selected();
    assert(board && board->init(NULL) == XIAOTAI_OK);
    fake_i2c_bus_t *bus0 = s_buses[0];
    assert(bus0 && s_board_i2c && s_cam_power_fn);

    /* A wiring probe may select the other bus only on a definite NACK. */
    assert(xiaotai_i2c_bus_probe(s_board_i2c, 0x55) == XIAOTAI_ERR_NOT_FOUND);
    bus0->probe_error = ESP_ERR_TIMEOUT;
    assert(xiaotai_i2c_bus_probe(s_board_i2c, 0x38) == XIAOTAI_ERR_TIMEOUT);
    bus0->probe_error = ESP_ERR_INVALID_ARG;
    assert(xiaotai_i2c_bus_probe(s_board_i2c, 0x38) == XIAOTAI_ERR_INVALID_ARG);
    bus0->probe_error = ESP_ERR_INVALID_STATE;
    assert(xiaotai_i2c_bus_probe(s_board_i2c, 0x38) == XIAOTAI_ERR_INVALID_STATE);
    bus0->probe_error = ESP_ERR_NO_MEM;
    assert(xiaotai_i2c_bus_probe(s_board_i2c, 0x38) == XIAOTAI_ERR_NO_MEM);
    bus0->probe_error = ESP_FAIL;
    assert(xiaotai_i2c_bus_probe(s_board_i2c, 0x38) == XIAOTAI_FAIL);
    bus0->probe_error = ESP_OK;
    assert(xiaotai_i2c_bus_probe(s_board_i2c, 0x38) == XIAOTAI_OK);

    const xiaotai_display_t *disp = board->display(NULL, 0);
    const xiaotai_audio_input_t *mic = board->audio_input(NULL, 0);
    const xiaotai_audio_output_t *spk = board->audio_output(NULL, 0);
    assert(disp && mic && spk);
    assert(disp->open(disp->self, NULL) == XIAOTAI_OK);

    /* 1) PCA9557 persistent handle reuse: 20 extra toggles must not add/rm device again. */
    for (unsigned i = 0; i < 20; ++i) {
        assert(s_cam_power_fn(s_cam_power_ctx, (i & 1u) != 0u) == XIAOTAI_OK);
    }
    const unsigned pca_adds_phase1 = atomic_load(&bus0->add_count[0x19]);
    const unsigned pca_rms_phase1 = atomic_load(&bus0->rm_count[0x19]);

    /* 2) Concurrent I2C0 stress: touch + PCA9557 + ES8311/ES7210 open/close(rm_device) + probe. */
    stress_ctx_t ctx = {
        .display = disp,
        .mic = mic,
        .speaker = spk,
        .bus = s_board_i2c,
    };
    pthread_t t_touch, t_pca, t_probe, t_audio;
    assert(pthread_create(&t_touch, NULL, touch_worker, &ctx) == 0);
    assert(pthread_create(&t_pca, NULL, pca_worker, &ctx) == 0);
    assert(pthread_create(&t_probe, NULL, probe_worker, &ctx) == 0);
    assert(pthread_create(&t_audio, NULL, audio_worker, &ctx) == 0);

    assert(pthread_join(t_audio, NULL) == 0);
    atomic_store(&ctx.stop, true);
    assert(pthread_join(t_touch, NULL) == 0);
    assert(pthread_join(t_pca, NULL) == 0);
    assert(pthread_join(t_probe, NULL) == 0);

    fprintf(stderr,
            "i2c0 stats: pca_phase1(add=%u rm=%u) stress(audio=%u touch=%u pca=%u probe=%u) "
            "wrong_status=%d overlap=%d failures=%u\n",
            pca_adds_phase1, pca_rms_phase1,
            atomic_load(&ctx.audio_iters), atomic_load(&ctx.touch_iters),
            atomic_load(&ctx.pca_iters), atomic_load(&ctx.probe_iters),
            atomic_load(&bus0->wrong_status_errors), atomic_load(&bus0->concurrent_bus_overlap),
            atomic_load(&ctx.failures));

    assert(pca_adds_phase1 == 1u);
    assert(pca_rms_phase1 == 0u);
    assert(atomic_load(&ctx.audio_iters) == 40u);
    assert(atomic_load(&ctx.touch_iters) > 0u);
    assert(atomic_load(&ctx.pca_iters) > 0u);
    assert(atomic_load(&ctx.probe_iters) > 0u);
    assert(atomic_load(&ctx.failures) == 0u);
    assert(atomic_load(&bus0->wrong_status_errors) == 0);
    assert(atomic_load(&bus0->concurrent_bus_overlap) == 0);
    /* PCA9557 stayed persistent across the entire stress run. */
    assert(atomic_load(&bus0->add_count[0x19]) == 1u);
    assert(atomic_load(&bus0->rm_count[0x19]) == 0u);
    /* Every ES8311 (0x18) and ES7210 (0x41) handle opened was cleanly removed. */
    assert(atomic_load(&bus0->add_count[0x18]) == 40u);
    assert(atomic_load(&bus0->rm_count[0x18]) == 40u);
    assert(atomic_load(&bus0->add_count[0x41]) == 40u);
    assert(atomic_load(&bus0->rm_count[0x41]) == 40u);

    /* 3) Second independent I2C bus (e.g. Mosaico V1.2 / Waveshare P4) with ES8311-only esp_codec_dev path. */
    xiaotai_i2c_bus_t *bus1_obj = NULL;
    const xiaotai_i2c_bus_config_t bus1_cfg = {.port = 1, .sda_pin = 7, .scl_pin = 8, .hz = 400000, .pullup = true};
    assert(xiaotai_i2c_bus_open(&bus1_cfg, &bus1_obj) == XIAOTAI_OK);
    fake_i2c_bus_t *bus1 = s_buses[1];
    assert(bus1);

    const xiaotai_audio_es8311_config_t audio1_cfg = {
        .bus = bus1_obj, .address = 0x19, .i2c_hz = 100000,
        .i2s_port = 1, .rate_hz = 16000, .mclk_multiple = 256,
        .amp_pin = -1, .mic_gain_db = 24, .group = 1,
    };
    const xiaotai_audio_input_t *mic1 = NULL;
    const xiaotai_audio_output_t *spk1 = NULL;
    assert(xiaotai_audio_es8311_create(&audio1_cfg, &mic1, &spk1) == XIAOTAI_OK);

    for (unsigned i = 0; i < 10; ++i) {
        const uint8_t oled_cmd[2] = {0x00, 0xaf};
        assert(xiaotai_i2c_bus_write(bus1_obj, 0x3c, oled_cmd, sizeof(oled_cmd)) == XIAOTAI_OK);
    }
    assert(atomic_load(&bus1->add_count[0x3c]) == 1u);
    assert(atomic_load(&bus1->rm_count[0x3c]) == 0u);

    stress_ctx_t ctx1 = {.mic = mic1, .speaker = spk1, .bus = bus1_obj};
    pthread_t t_audio1, t_probe1;
    assert(pthread_create(&t_probe1, NULL, probe_worker, &ctx1) == 0);
    assert(pthread_create(&t_audio1, NULL, audio_worker, &ctx1) == 0);
    assert(pthread_join(t_audio1, NULL) == 0);
    atomic_store(&ctx1.stop, true);
    assert(pthread_join(t_probe1, NULL) == 0);

    assert(atomic_load(&ctx1.failures) == 0u);
    assert(atomic_load(&bus1->wrong_status_errors) == 0);
    assert(atomic_load(&bus1->concurrent_bus_overlap) == 0);
    assert(atomic_load(&bus1->add_count[0x19]) == 40u);
    assert(atomic_load(&bus1->rm_count[0x19]) == 40u);

    /* 4) rm_device failure must NOT be silently ignored or leak the handle:
     * error is logged/recorded, and the handle is retained & reclaimed on retry. */
    assert(mic1->open(mic1->self) == XIAOTAI_OK);
    assert(atomic_load(&bus1->add_count[0x19]) == 41u);
    assert(atomic_load(&bus1->rm_count[0x19]) == 40u);
    const unsigned logs_before = atomic_load(&s_esp_error_logs);
    atomic_store(&bus1->fail_next_rm, 1);
    assert(mic1->close(mic1->self) == XIAOTAI_OK);
    char report_line[256] = {0};
    xiaotai_audio_es8311_report(mic1, capture_report, report_line);
    assert(strstr(report_line, "last 0x0)") == NULL);
    assert(atomic_load(&s_esp_error_logs) > logs_before);
    /* Failed rm_device did not delete the device yet; next bus op retries and reclaims it. */
    assert(atomic_load(&bus1->rm_count[0x19]) == 40u);
    assert(xiaotai_i2c_bus_probe(bus1_obj, 0x38) == XIAOTAI_OK);
    assert(atomic_load(&bus1->rm_count[0x19]) == 41u);

    /* 5) Cached device release failure retains the cached slot (no leak, no duplicate add)
     * and succeeds on retry. */
    atomic_store(&bus1->fail_next_rm, 1);
    assert(xiaotai_i2c_bus_esp_release_cached(bus1_obj) == XIAOTAI_ERR_INVALID_STATE);
    assert(atomic_load(&bus1->rm_count[0x3c]) == 0u);
    const uint8_t oled_cmd2[2] = {0x00, 0xae};
    assert(xiaotai_i2c_bus_write(bus1_obj, 0x3c, oled_cmd2, sizeof(oled_cmd2)) == XIAOTAI_OK);
    assert(atomic_load(&bus1->add_count[0x3c]) == 1u);
    assert(xiaotai_i2c_bus_esp_release_cached(bus1_obj) == XIAOTAI_OK);
    assert(atomic_load(&bus1->rm_count[0x3c]) == 1u);

    /* 6) Sustained rm_device failures beyond retired capacity (16):
     * once full, new unmanaged add_device must be rejected with XIAOTAI_ERR_BUSY
     * so no handle is ever dropped; once recovered, all pending handles drain
     * and total_add == total_rm with zero LSan leaks. */
    atomic_store(&bus1->force_rm_fail, true);
    unsigned added_under_fault = 0;
    unsigned rejected_busy = 0;
    for (unsigned i = 0; i < 20; ++i) {
        void *dev = NULL;
        const xiaotai_err_t add_err = xiaotai_i2c_bus_esp_add_device(bus1_obj, 0x20, 100000, &dev);
        if (add_err == XIAOTAI_OK) {
            assert(dev != NULL);
            ++added_under_fault;
            assert(xiaotai_i2c_bus_esp_rm_device(bus1_obj, dev) == XIAOTAI_ERR_INVALID_STATE);
        } else {
            assert(add_err == XIAOTAI_ERR_BUSY);
            assert(dev == NULL);
            ++rejected_busy;
        }
    }
    assert(added_under_fault == 16u);
    assert(rejected_busy == 4u);
    assert(atomic_load(&bus1->add_count[0x20]) == 16u);
    assert(atomic_load(&bus1->rm_count[0x20]) == 0u);

    /* Fill all 8 persistent cache slots while retired[16] is full, then verify
     * a 9th address (ephemeral write) is also rejected with XIAOTAI_ERR_BUSY. */
    const uint8_t byte_cmd = 0x55;
    for (uint8_t addr = 0x50; addr < 0x58; ++addr) {
        assert(xiaotai_i2c_bus_write(bus1_obj, addr, &byte_cmd, 1) == XIAOTAI_OK);
    }
    assert(xiaotai_i2c_bus_write(bus1_obj, 0x58, &byte_cmd, 1) == XIAOTAI_ERR_BUSY);
    assert(atomic_load(&bus1->add_count[0x58]) == 0u);

    /* Recover: subsequent bus op drains all 16 retired handles and unblocks new adds. */
    atomic_store(&bus1->force_rm_fail, false);
    assert(xiaotai_i2c_bus_probe(bus1_obj, 0x38) == XIAOTAI_OK);
    assert(atomic_load(&bus1->rm_count[0x20]) == 16u);

    void *dev_after = NULL;
    assert(xiaotai_i2c_bus_esp_add_device(bus1_obj, 0x20, 100000, &dev_after) == XIAOTAI_OK);
    assert(dev_after != NULL);
    assert(xiaotai_i2c_bus_esp_rm_device(bus1_obj, dev_after) == XIAOTAI_OK);
    assert(atomic_load(&bus1->add_count[0x20]) == 17u);
    assert(atomic_load(&bus1->rm_count[0x20]) == 17u);

    /* Release the 8 cached test slots and verify total_add == total_rm across bus1. */
    assert(xiaotai_i2c_bus_esp_release_cached(bus1_obj) == XIAOTAI_OK);
    unsigned total_add = 0, total_rm = 0;
    for (unsigned addr = 0; addr < 128; ++addr) {
        total_add += atomic_load(&bus1->add_count[addr]);
        total_rm += atomic_load(&bus1->rm_count[addr]);
    }
    assert(total_add == total_rm);

    /* The expander holds its handle for good, so releasing the cached ones leaves it on the bus. */
    assert(xiaotai_i2c_bus_esp_release_cached(s_board_i2c) == XIAOTAI_OK);
    assert(atomic_load(&bus0->rm_count[0x19]) == 0u);
    assert(s_cam_power_fn(s_cam_power_ctx, false) == XIAOTAI_OK);
    xiaotai_mem_free(mic1->self);
    xiaotai_mem_free(bus1_obj);
    free(s_buses[1]);
    s_buses[1] = NULL;

    return 0;
}
