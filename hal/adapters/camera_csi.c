// SPDX-License-Identifier: MIT
/* Sensor control and HAL frame adaptation. The port owns capture and DMA. */
#include "xiaotai/drivers/camera_csi.h"
#include "xiaotai/hal.h"
#include "camera_query.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/i2c.h"
#include "xiaotai/port/os.h"
#include <stdio.h>

#define SCCB_TIMEOUT_MS 20
#define SCCB_OPEN_ATTEMPTS 10
#define SCCB_RETRY_MS 10
#define SCCB_RETRY_WINDOW_US 100000

typedef struct {
    xiaotai_camera_t part;
    xiaotai_camera_csi_config_t config;
    const xiaotai_camera_csi_ops_t *ops;
    const xiaotai_i2c_ops_t *bus;
    xiaotai_i2c_t *sensor;
    xiaotai_stream_t *stream;
    xiaotai_loan_t *loan;
    xiaotai_camera_frame_t *borrower;
    const uint8_t *pixels;
    bool powered, running;
    uint16_t sensor_id;
    uint32_t frames, skipped, errors, opens, buffers, capacity;
    xiaotai_err_t last_error;
} csi_t;

static csi_t s_csi;

static int discover(csi_t *c)
{
    if (!xiaotai_camera_query) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_camera_query(XIAOTAI_CHIP_CAMERA);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap) || cap->ops_size < sizeof(*c->ops))
        return XIAOTAI_ERR_INVALID_SIZE;
    const uint32_t bits = XIAOTAI_CAMERA_CAPTURE | XIAOTAI_CAMERA_CSI_QUEUE;
    const xiaotai_camera_csi_ops_t *ops = cap->ops;
    if (cap->id != XIAOTAI_CHIP_CAMERA || cap->major != 1 || cap->minor < 4 ||
        (cap->features & bits) != bits || !cap->limit || !ops || !ops->base.stream.open ||
        !ops->base.stream.close || !ops->base.stream.acquire || !ops->base.stream.release ||
        !ops->prepare_csi || !ops->open_csi || !ops->start_csi || !ops->csi_info)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    cap = xiaotai_camera_query(XIAOTAI_CHIP_I2C);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap) || cap->ops_size < sizeof(*c->bus))
        return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_i2c_ops_t *bus = cap->ops;
    if (cap->id != XIAOTAI_CHIP_I2C || cap->major != 1 || cap->limit < 3 ||
        !bus || !bus->open || !bus->transfer) return XIAOTAI_ERR_NOT_SUPPORTED;
    c->ops = ops;
    c->bus = bus;
    return XIAOTAI_OK;
}

static int read_reg(csi_t *c, uint16_t reg, uint8_t *value)
{
    const uint8_t tx[] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    return c->bus->transfer(c->sensor, c->config.sensor_address, tx, sizeof(tx), value, 1, SCCB_TIMEOUT_MS);
}

static int open_sensor(csi_t *c, uint32_t port, uint32_t hz)
{
    const int64_t start = xiaotai_time_us();
    for (unsigned attempt = 1; attempt <= SCCB_OPEN_ATTEMPTS; ++attempt) {
        xiaotai_i2c_t *sensor = NULL;
        int err = c->bus->open(port, hz, &sensor);
        if (!err) c->sensor = sensor;
        if (err != XIAOTAI_ERR_BUSY || attempt == SCCB_OPEN_ATTEMPTS) return err;

        /* A shared-bus poll may win the lock after CSI initialization. */
        if (xiaotai_time_us() - start >= SCCB_RETRY_WINDOW_US - SCCB_RETRY_MS * 1000) break;
        xiaotai_delay_ms(SCCB_RETRY_MS);
        if (xiaotai_time_us() - start >= SCCB_RETRY_WINDOW_US) break;
    }
    return XIAOTAI_ERR_BUSY;
}

static int prepare(csi_t *c)
{
    int err = discover(c);
    if (err) return err;
    int port = xiaotai_i2c_bus_port(c->config.sccb);
    if (port < 0) return XIAOTAI_ERR_NOT_FOUND;
    uint32_t hz = c->config.sccb_hz ? c->config.sccb_hz : 100000U;
    err = c->ops->prepare_csi(0, (uint32_t)port, hz);
    if (err) return err;
    /* The board owns the physical controller for this endpoint's lifetime.
     * Keep one logical client across streams, including power cycles. */
    if (!c->sensor) {
        err = open_sensor(c, (uint32_t)port, hz);
        if (err) return err;
    }
    if (!c->config.sensor_id_reg) return XIAOTAI_OK;
    uint8_t hi, lo;
    err = read_reg(c, c->config.sensor_id_reg, &hi);
    if (!err) err = read_reg(c, (uint16_t)(c->config.sensor_id_reg + 1U), &lo);
    if (err) return err;
    c->sensor_id = (uint16_t)(hi << 8 | lo);
    return c->sensor_id == c->config.sensor_id ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
}

static int power(void *self, bool enabled)
{
    csi_t *c = self;
    if (c->stream) return XIAOTAI_ERR_INVALID_STATE;
    c->last_error = enabled ? prepare(c) : XIAOTAI_OK;
    c->powered = enabled && !c->last_error;
    return c->last_error;
}

static int setup(csi_t *c)
{
    for (size_t i = 0; i < c->config.setup_count; ++i) {
        const xiaotai_camera_csi_reg_t *change = &c->config.setup[i];
        uint8_t old = 0;
        int err = change->mask == 0xff ? XIAOTAI_OK : read_reg(c, change->reg, &old);
        if (err) return err;
        const uint8_t tx[] = {(uint8_t)(change->reg >> 8), (uint8_t)change->reg,
            (uint8_t)((old & ~change->mask) | (change->value & change->mask))};
        err = c->bus->transfer(c->sensor, c->config.sensor_address, tx, sizeof(tx), NULL, 0, SCCB_TIMEOUT_MS);
        if (err) return err;
    }
    return XIAOTAI_OK;
}

static int return_loan(csi_t *c)
{
    int err = c->ops->base.stream.release(c->loan);
    if (err) return err;
    c->loan = NULL;
    if (c->borrower) c->borrower->data = NULL;
    c->borrower = NULL;
    c->pixels = NULL;
    return XIAOTAI_OK;
}

static int stop(void *self)
{
    csi_t *c = self;
    if (!c->stream) return XIAOTAI_OK;
    if (c->borrower) return XIAOTAI_ERR_INVALID_STATE;
    c->running = false;
    /* Metadata failure can leave a private loan never published to HAL. */
    int err = c->loan ? return_loan(c) : XIAOTAI_OK;
    if (!err) err = c->ops->base.stream.close(c->stream, UINT32_MAX);
    if (!err) c->stream = NULL;
    else c->last_error = err;
    return err;
}

static int start(void *self, const xiaotai_camera_mode_t *mode)
{
    csi_t *c = self;
    if (!mode) return XIAOTAI_ERR_INVALID_ARG;
    if (c->stream || !c->powered) return XIAOTAI_ERR_INVALID_STATE;
    if (mode->width != c->config.width || mode->height != c->config.height ||
        mode->format != XIAOTAI_CAMERA_YUV420_PAIRED) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_stream_config_t config = {.struct_size = sizeof(config), .mode = XIAOTAI_CAMERA_CAPTURE,
        .format = XIAOTAI_FORMAT_YUV420_PAIRED, .width = mode->width, .height = mode->height};
    /* HAL fps is a hint. The sensor's configured rate is exact. */
    const xiaotai_camera_csi_options_t options = {.struct_size = sizeof(options),
        .fps = c->config.fps, .buffers = c->config.buffers};
    ++c->opens;
    uint32_t alignment;
    int err = c->ops->open_csi(&config, &options, &c->stream, &alignment);
    if (!err) err = setup(c);
    if (!err) err = c->ops->start_csi(c->stream);
    if (err) {
        int cleanup = stop(c);
        if (cleanup) err = cleanup;
    }
    c->running = !err;
    c->last_error = err;
    return err;
}

static int borrow(void *self, xiaotai_camera_frame_t *frame)
{
    csi_t *c = self;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (!c->running || c->loan) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_buffer_t b = {.struct_size = sizeof(b)};
    int err = c->ops->base.stream.acquire(c->stream, &c->loan, &c->pixels, &b, 0);
    if (err == XIAOTAI_ERR_TIMEOUT) return XIAOTAI_ERR_NOT_FOUND;
    if (!err) {
        xiaotai_camera_csi_info_t info = {.struct_size = sizeof(info)};
        err = c->ops->csi_info(c->loan, &info);
        if (!err) {
            c->borrower = frame;
            *frame = (xiaotai_camera_frame_t){.data = c->pixels, .size = b.bytes, .width = b.width,
                .height = b.height, .rows = b.height, .format = XIAOTAI_CAMERA_YUV420_PAIRED,
                .captured_us = (int64_t)b.timestamp_us, .sequence = info.sequence, .skipped = info.skipped};
            c->buffers = info.buffers;
            c->capacity = b.capacity;
            c->skipped += info.skipped;
            c->errors += info.errors;
            ++c->frames;
            return XIAOTAI_OK;
        }
        int cleanup = return_loan(c);
        if (cleanup) err = cleanup;
    }
    c->running = false;
    ++c->errors;
    c->last_error = err;
    return err;
}

static int release(void *self, xiaotai_camera_frame_t *frame)
{
    csi_t *c = self;
    if (!frame || frame != c->borrower || frame->data != c->pixels) return XIAOTAI_ERR_INVALID_ARG;
    return return_loan(c);
}

xiaotai_err_t xiaotai_camera_csi_create(const xiaotai_camera_csi_config_t *config, const xiaotai_camera_t **camera)
{
    if (camera) *camera = NULL;
    if (!config || !camera || !config->sccb || !config->width || !config->height ||
        (config->setup_count && !config->setup))
        return XIAOTAI_ERR_INVALID_ARG;
    if (s_csi.part.self) return XIAOTAI_ERR_INVALID_STATE;
    csi_t *c = &s_csi;
    c->config = *config;
    c->part = (xiaotai_camera_t){
        .desc = {.formats = XIAOTAI_CAMERA_YUV420_PAIRED, .max_width = config->width, .max_height = config->height,
                 .min_width = config->width, .min_height = config->height, .max_fps = config->fps,
                 .rotation = config->rotation},
        .set_power = power, .open = start, .close = stop, .borrow = borrow,
        .release = release, .self = c};
    *camera = &c->part;
    return XIAOTAI_OK;
}

void xiaotai_camera_csi_report(const xiaotai_camera_t *camera, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!camera || !write) return;
    const csi_t *c = camera->self;
    char line[200];
    snprintf(line, sizeof(line),
             "camera csi sensor 0x%02x id 0x%04x, %ux%u yuv420: %s, %s (opens %u, last 0x%x), "
             "%u frames, %u skipped, %u errors, %u buffers of %u bytes",
             (unsigned)c->config.sensor_address, (unsigned)c->sensor_id, (unsigned)c->config.width,
             (unsigned)c->config.height, c->sensor ? "video ready" : "video not started",
             c->running ? "streaming" : c->stream ? "close required" : "stopped",
             (unsigned)c->opens, (unsigned)c->last_error,
             (unsigned)c->frames, (unsigned)c->skipped, (unsigned)c->errors, (unsigned)c->buffers,
             (unsigned)c->capacity);
    write(ctx, line);
}
