// SPDX-License-Identifier: MIT
/* Board power and frame delivery. The chip owns the sensor, SCCB and DMA. */
#include "xiaotai/drivers/camera_dvp.h"
#include "xiaotai/hal.h"
#include "camera_query.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/os.h"
#include <stdio.h>

typedef struct {
    xiaotai_camera_t camera;
    xiaotai_camera_dvp_config_t config;
    const xiaotai_camera_dvp_ops_t *ops;
    xiaotai_stream_t *stream;
    xiaotai_loan_t *loan;
    xiaotai_camera_frame_t *borrower;
    const uint8_t *pixels;
    bool powered, stopping;
    uint32_t sensor;
    xiaotai_err_t last_error;
    uint32_t opens, frames, sequence;
} dvp_t;

static xiaotai_err_t set_power(void *self, bool enabled)
{
    dvp_t *d = self;
    if (d->stream && !enabled) return XIAOTAI_ERR_INVALID_STATE;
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
    if (d->stream) return XIAOTAI_ERR_INVALID_STATE;
    if (!d->powered) return XIAOTAI_ERR_INVALID_STATE;
    if (mode->format != XIAOTAI_CAMERA_YUV422 || mode->width != c->width || mode->height != c->height ||
        c->width != 320U || c->height != 240U)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    int port = xiaotai_i2c_bus_port(c->sccb);
    if (port < 0) return XIAOTAI_ERR_NOT_FOUND;
    const xiaotai_stream_config_t config = {.struct_size = sizeof(config), .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = XIAOTAI_FORMAT_YUYV, .width = c->width, .height = c->height};
    const xiaotai_camera_dvp_options_t options = {.struct_size = sizeof(options), .controller = (uint32_t)port,
        .xclk_hz = c->xclk_hz, .buffers = c->buffers, .sensor_id = c->sensor_id,
        .alternate_sensor_id = c->alternate_sensor_id};
    uint32_t alignment;
    d->last_error = d->ops->open_dvp(&config, &options, &d->stream, &alignment, &d->sensor);
    if (!d->last_error) ++d->opens;
    return d->last_error;
}

static xiaotai_err_t close_camera(void *self)
{
    dvp_t *d = self;
    if (d->loan) return XIAOTAI_ERR_INVALID_STATE;
    if (!d->stream) return XIAOTAI_OK;
    d->stopping = true;
    d->last_error = d->ops->base.base.stream.close(d->stream, UINT32_MAX);
    if (!d->last_error) {
        d->stream = NULL;
        d->stopping = false;
    }
    return d->last_error;
}

static xiaotai_err_t borrow(void *self, xiaotai_camera_frame_t *frame)
{
    dvp_t *d = self;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!d->stream || d->stopping || d->loan) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_buffer_t info = {.struct_size = sizeof(info)};
    int err = d->ops->base.base.stream.acquire(d->stream, &d->loan, &d->pixels, &info, 0);
    if (err == XIAOTAI_ERR_TIMEOUT) return XIAOTAI_ERR_NOT_FOUND;
    if (err) return err;
    d->borrower = frame;
    ++d->frames;
    *frame = (xiaotai_camera_frame_t){
        .data = d->pixels, .size = info.bytes, .width = info.width, .height = info.height,
        .rows = info.height, .format = XIAOTAI_CAMERA_YUV422,
        .captured_us = (int64_t)info.timestamp_us, .sequence = ++d->sequence,
    };
    return XIAOTAI_OK;
}

static xiaotai_err_t release(void *self, xiaotai_camera_frame_t *frame)
{
    dvp_t *d = self;
    if (!frame || frame != d->borrower || frame->data != d->pixels) return XIAOTAI_ERR_INVALID_ARG;
    int err = d->ops->base.base.stream.release(d->loan);
    if (err) return err;
    d->loan = NULL;
    d->borrower = NULL;
    d->pixels = NULL;
    frame->data = NULL;
    return XIAOTAI_OK;
}

static int discover(const xiaotai_camera_dvp_ops_t **out)
{
    if (!xiaotai_camera_query) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *api = xiaotai_camera_query(XIAOTAI_CHIP_DISCOVERY);
    if (!api || api->struct_size < sizeof(*api) || api->id != XIAOTAI_CHIP_DISCOVERY ||
        api->major != XIAOTAI_CHIP_API_VERSION_MAJOR) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_camera_query(XIAOTAI_CHIP_CAMERA);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap)) return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t bits = XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_DVP_CAPTURE;
    if (cap->id != XIAOTAI_CHIP_CAMERA || cap->major != 1 || cap->minor < 5 ||
        (cap->features & bits) != bits || !cap->limit || !cap->ops) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->ops_size < sizeof(**out)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_camera_dvp_ops_t *ops = cap->ops;
    const xiaotai_stream_ops_t *io = &ops->base.base.stream;
    if (!io->open || !io->acquire || !io->release || !io->close || !ops->open_dvp ||
        cap->limit < 320U * 240U * 2U) return XIAOTAI_ERR_NOT_SUPPORTED;
    *out = ops;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_camera_dvp_create(const xiaotai_camera_dvp_config_t *config, const xiaotai_camera_t **camera)
{
    static dvp_t part;
    const xiaotai_camera_dvp_ops_t *ops;
    int err = discover(&ops);
    if (err) return err;
    if (!config || !config->sccb || !camera || !config->xclk_hz) return XIAOTAI_ERR_INVALID_ARG;
    if (part.camera.self) return XIAOTAI_ERR_INVALID_STATE;
    dvp_t *d = &part;
    d->ops = ops;
    d->config = *config;
    d->camera = (xiaotai_camera_t){
        .desc = {.formats = XIAOTAI_CAMERA_YUV422, .max_width = config->width, .max_height = config->height,
                 .min_width = config->width, .min_height = config->height, .rotation = config->rotation},
        .set_power = set_power, .open = open_camera, .close = close_camera, .borrow = borrow, .release = release,
        .self = d,
    };
    *camera = &d->camera;
    return XIAOTAI_OK;
}

void xiaotai_camera_dvp_report(const xiaotai_camera_t *camera, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!camera || !write || !camera->self || camera->open != open_camera) return;
    const dvp_t *d = camera->self;
    char line[160];
    snprintf(line, sizeof(line), "camera dvp %ux%u yuv422, sensor 0x%04x: %s%s (opens %u, last 0x%x), frames %u",
             (unsigned)d->config.width, (unsigned)d->config.height, (unsigned)d->sensor,
             d->powered ? "powered" : "off", d->stream ? ", open" : "", (unsigned)d->opens, (unsigned)d->last_error,
             (unsigned)d->frames);
    write(ctx, line);
}
