// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/camera_dvp.h through Espressif's esp32-camera on
 * the ESP32-S3's LCD_CAM port. The sensor's SCCB uses the board's I2C bus as
 * it is (the driver adds its device and removes it on deinit, never the bus).
 * Frames are packed YUV422 in external RAM; the DMA staging stays in internal
 * RAM, bounded by CONFIG_CAMERA_DMA_BUFFER_SIZE_MAX. No task of its own:
 * borrow() takes a frame only when the driver has one ready, so it never
 * waits on the driver's own frame timeout. */
#include "xiaotai/drivers/camera_dvp.h"

#include <stdio.h>
#include <string.h>

#include "sdkconfig.h"
#include "../../esp-idf/i2c_bus_esp.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#if CONFIG_IDF_TARGET_ESP32S3
#include "esp_camera.h"

#if CONFIG_CAMERA_PSRAM_DMA
#error "The DVP camera keeps its DMA staging in internal RAM: disable CONFIG_CAMERA_PSRAM_DMA"
#endif

typedef struct {
    xiaotai_camera_t camera;
    xiaotai_camera_dvp_config_t config;
    bool powered, open;
    camera_fb_t *loan;
    uint16_t sensor;
    xiaotai_err_t last_error;
    uint32_t opens, frames, sequence;
} dvp_t;

static xiaotai_err_t set_power(void *self, bool enabled)
{
    dvp_t *d = self;
    if (d->open && !enabled) return XIAOTAI_ERR_INVALID_STATE;
    if (d->config.power) {
        const xiaotai_err_t err = d->config.power(d->config.power_ctx, enabled);
        if (err != XIAOTAI_OK) return err;
    }
    if (enabled && !d->powered && d->config.power_settle_ms) xiaotai_delay_ms(d->config.power_settle_ms);
    d->powered = enabled;
    return XIAOTAI_OK;
}

static xiaotai_err_t open_camera(void *self, const xiaotai_camera_mode_t *mode)
{
    dvp_t *d = self;
    const xiaotai_camera_dvp_config_t *c = &d->config;
    if (!mode) return XIAOTAI_ERR_INVALID_ARG;
    if (d->open) return XIAOTAI_ERR_INVALID_STATE;
    if (!d->powered) return XIAOTAI_ERR_INVALID_STATE;
    if (mode->format != XIAOTAI_CAMERA_YUV422 || mode->width != c->width || mode->height != c->height ||
        c->width != 320U || c->height != 240U)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    camera_config_t native = {
        .pin_pwdn = -1, .pin_reset = -1, /* the board switches the supply */
        .pin_xclk = c->xclk_pin, .xclk_freq_hz = (int)c->xclk_hz,
        .ledc_timer = (ledc_timer_t)c->xclk_timer, .ledc_channel = (ledc_channel_t)c->xclk_channel,
        .pin_sccb_sda = -1, .pin_sccb_scl = -1, .sccb_i2c_port = 0,
        .pin_d0 = c->data_pins[0], .pin_d1 = c->data_pins[1], .pin_d2 = c->data_pins[2], .pin_d3 = c->data_pins[3],
        .pin_d4 = c->data_pins[4], .pin_d5 = c->data_pins[5], .pin_d6 = c->data_pins[6], .pin_d7 = c->data_pins[7],
        .pin_vsync = c->vsync_pin, .pin_href = c->href_pin, .pin_pclk = c->pclk_pin,
        .pixel_format = PIXFORMAT_YUV422, .frame_size = FRAMESIZE_QVGA, .jpeg_quality = 12,
        .fb_count = c->buffers, .fb_location = CAMERA_FB_IN_PSRAM, .grab_mode = CAMERA_GRAB_LATEST,
    };
    /* The SCCB goes through the I2C port the board opened; hold the shared bus
     * lock while esp_camera_init() probes and configures the sensor over SCCB. */
    native.sccb_i2c_port = xiaotai_i2c_bus_port(c->sccb);
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(c->sccb);
    if (lock_err != XIAOTAI_OK) {
        d->last_error = lock_err;
        return lock_err;
    }
    const esp_err_t err = esp_camera_init(&native);
    xiaotai_i2c_bus_esp_unlock(c->sccb);
    if (err != ESP_OK) {
        d->last_error = err == ESP_ERR_NO_MEM ? XIAOTAI_ERR_NO_MEM : XIAOTAI_ERR_NOT_FOUND;
        return d->last_error;
    }
    const sensor_t *sensor = esp_camera_sensor_get();
    d->sensor = sensor ? sensor->id.PID : 0;
    d->open = true;
    ++d->opens;
    if ((c->sensor_id || c->alternate_sensor_id) && d->sensor != c->sensor_id && d->sensor != c->alternate_sensor_id) {
        d->last_error = XIAOTAI_ERR_NOT_SUPPORTED;
        return d->last_error;
    }
    d->last_error = XIAOTAI_OK;
    return XIAOTAI_OK;
}

static xiaotai_err_t close_camera(void *self)
{
    dvp_t *d = self;
    if (d->loan) return XIAOTAI_ERR_INVALID_STATE;
    if (!d->open) return XIAOTAI_OK;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(d->config.sccb);
    if (lock_err != XIAOTAI_OK) return lock_err;
    const esp_err_t err = esp_camera_deinit();
    xiaotai_i2c_bus_esp_unlock(d->config.sccb);
    d->open = false;
    return err == ESP_OK ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t borrow(void *self, xiaotai_camera_frame_t *frame)
{
    dvp_t *d = self;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!d->open || d->loan) return XIAOTAI_ERR_INVALID_STATE;
    if (!esp_camera_available_frames()) return XIAOTAI_ERR_NOT_FOUND;
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) return XIAOTAI_ERR_NOT_FOUND;
    d->loan = fb;
    ++d->frames;
    *frame = (xiaotai_camera_frame_t){
        .data = fb->buf, .size = fb->len, .width = (uint16_t)fb->width, .height = (uint16_t)fb->height,
        .rows = (uint16_t)fb->height, .format = XIAOTAI_CAMERA_YUV422,
        .captured_us = (int64_t)fb->timestamp.tv_sec * 1000000 + fb->timestamp.tv_usec, .sequence = ++d->sequence,
    };
    return XIAOTAI_OK;
}

static xiaotai_err_t release(void *self, xiaotai_camera_frame_t *frame)
{
    dvp_t *d = self;
    if (!frame || !d->loan || frame->data != d->loan->buf) return XIAOTAI_ERR_INVALID_ARG;
    esp_camera_fb_return(d->loan);
    d->loan = NULL;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *config, const xiaotai_camera_t **camera)
{
    static dvp_t *s_part; /* the port has one camera: create once */
    if (!config || !config->sccb || !camera || !config->xclk_hz) return XIAOTAI_ERR_INVALID_ARG;
    if (s_part) return XIAOTAI_ERR_INVALID_STATE;
    dvp_t *d = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*d));
    if (!d) return XIAOTAI_ERR_NO_MEM;
    d->config = *config;
    if (!d->config.buffers) d->config.buffers = 2;
    d->camera = (xiaotai_camera_t){
        .desc = {.formats = XIAOTAI_CAMERA_YUV422, .max_width = config->width, .max_height = config->height,
                 .min_width = config->width, .min_height = config->height, .rotation = config->rotation},
        .set_power = set_power, .open = open_camera, .close = close_camera, .borrow = borrow, .release = release,
        .self = d,
    };
    s_part = d;
    *camera = &d->camera;
    return XIAOTAI_OK;
}

void xiaotai_camera_dvp_report(const xiaotai_camera_t *camera, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!camera || !write) return;
    const dvp_t *d = camera->self;
    char line[160];
    snprintf(line, sizeof(line), "camera dvp %ux%u yuv422, sensor 0x%04x: %s%s (opens %u, last 0x%x), frames %u",
             (unsigned)d->config.width, (unsigned)d->config.height, (unsigned)d->sensor,
             d->powered ? "powered" : "off", d->open ? ", open" : "", (unsigned)d->opens, (unsigned)d->last_error,
             (unsigned)d->frames);
    write(ctx, line);
}

#else /* no DVP port driver for this chip */

xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *config, const xiaotai_camera_t **camera)
{
    (void)config;
    (void)camera;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void xiaotai_camera_dvp_report(const xiaotai_camera_t *camera, xiaotai_hal_write_fn_t write, void *ctx)
{
    (void)camera;
    (void)write;
    (void)ctx;
}

#endif
