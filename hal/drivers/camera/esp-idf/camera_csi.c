// SPDX-License-Identifier: MIT
/* ESP-IDF: xiaotai/drivers/camera_csi.h on esp_video (the MIPI CSI V4L2
 * device). Taken over from the 2.x CSI camera part, smaller: user-pointer
 * frame buffers in external RAM aligned to its cache line, one loan at a time,
 * the newest frame delivered and older ready ones handed back. Both
 * hold_dma_clock() (dw_gdma_new_channel) and VIDIOC_STREAMON are pinned to
 * Core 0 so DW-GDMA channels attach to ESP-IDF's private shared "dw_gdma0"
 * interrupt group on the same core as MIPI-DSI panels (e.g. ST7701), even when
 * the caller task runs on Core 1 or unpinned. */
#include "xiaotai/drivers/camera_csi.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <unistd.h>

#include "driver/i2c_master.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_private/dw_gdma.h"
#include "esp_private/esp_cache_private.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_video_ioctl.h"
#include "linux/videodev2.h"
#include "../../esp-idf/i2c_bus_esp.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define MAX_BUFFERS 4U
#define SCCB_TIMEOUT_MS 20
#define CORE0_HELPER_STACK_BYTES 6144U
#define CORE0_HELPER_PRIORITY 5U

#if (defined(CONFIG_FREERTOS_UNICORE) && CONFIG_FREERTOS_UNICORE) || \
    (defined(CONFIG_FREERTOS_NUMBER_OF_CORES) && (CONFIG_FREERTOS_NUMBER_OF_CORES <= 1)) || \
    (defined(portNUM_PROCESSORS) && (portNUM_PROCESSORS <= 1))
#define CSI_SINGLE_CORE 1
#else
#define CSI_SINGLE_CORE 0
#if !defined(INC_TASK_H)
struct tskTaskControlBlock;
/* Declared in ESP-IDF freertos/idf_additions.h; returns the pinned core ID or
 * tskNO_AFFINITY for unpinned tasks (passing NULL queries the current task). */
extern int xTaskGetCoreID(struct tskTaskControlBlock *xTask);
#endif
#endif

typedef struct {
    xiaotai_camera_t part;
    xiaotai_camera_csi_config_t config;
    i2c_master_dev_handle_t sensor;
    dw_gdma_channel_handle_t dma_guard;
    bool video_ready, powered, queue_faulted;
    int fd;
    unsigned buffers;
    uint8_t *pool[MAX_BUFFERS];
    size_t capacity, image_bytes, alignment;
    int loan;                       /* index on loan, -1: none */
    uint16_t sensor_id;
    uint32_t frames, skipped, errors, opens;
    xiaotai_err_t last_error;
    int last_errno;
} csi_t;

static csi_t s_csi;
static bool s_created;

static xiaotai_err_t v4l_error(int error)
{
    switch (error) {
    case ENOMEM: return XIAOTAI_ERR_NO_MEM;
    case EINVAL: return XIAOTAI_ERR_INVALID_ARG;
    case EBUSY:
    case EBADF: return XIAOTAI_ERR_INVALID_STATE;
    case ENODEV: return XIAOTAI_ERR_NOT_FOUND;
    case ESRCH:
    case ENOTSUP: return XIAOTAI_ERR_NOT_SUPPORTED;
    case ETIMEDOUT: return XIAOTAI_ERR_TIMEOUT;
    default: return XIAOTAI_FAIL;
    }
}

static xiaotai_err_t ioctl_error(csi_t *c)
{
    c->last_errno = errno;
    return v4l_error(c->last_errno);
}

static xiaotai_err_t sccb_read(csi_t *c, uint16_t reg, uint8_t *value)
{
    const uint8_t address[] = {(uint8_t)(reg >> 8), (uint8_t)reg};
    return xiaotai_i2c_bus_esp_transmit_receive(c->config.sccb, c->sensor, address, sizeof(address), value, 1,
                                                SCCB_TIMEOUT_MS) == XIAOTAI_OK
               ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t sccb_write(csi_t *c, uint16_t reg, uint8_t value)
{
    const uint8_t data[] = {(uint8_t)(reg >> 8), (uint8_t)reg, value};
    return xiaotai_i2c_bus_esp_transmit(c->config.sccb, c->sensor, data, sizeof(data), SCCB_TIMEOUT_MS) == XIAOTAI_OK
               ? XIAOTAI_OK : XIAOTAI_FAIL;
}

typedef xiaotai_err_t (*csi_core0_fn_t)(void *arg);

typedef struct {
    csi_core0_fn_t fn;
    void *arg;
    xiaotai_err_t err;
    xiaotai_signal_t done;
} csi_core0_ctx_t;

static void csi_core0_worker(void *arg)
{
    csi_core0_ctx_t *ctx = (csi_core0_ctx_t *)arg;
    ctx->err = ctx->fn(ctx->arg);
    xiaotai_signal_give(&ctx->done);
    xiaotai_task_exit();
}

static bool csi_pinned_to_core0(void)
{
#if CSI_SINGLE_CORE
    return true;
#else
    return xTaskGetCoreID(NULL) == 0;
#endif
}

static xiaotai_err_t run_on_core0(const char *task_name, csi_core0_fn_t fn, void *arg)
{
    if (csi_pinned_to_core0()) return fn(arg);
    /* Keep the completion signal and context strictly in internal RAM so
     * ESP-IDF's StaticSemaphore_t contract holds even when the caller's stack
     * lives in external RAM (XIAOTAI_MEM_BULK). */
    csi_core0_ctx_t *ctx = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*ctx));
    if (!ctx) return XIAOTAI_ERR_NO_MEM;
    ctx->fn = fn;
    ctx->arg = arg;
    ctx->err = XIAOTAI_FAIL;
    xiaotai_err_t err = xiaotai_signal_init(&ctx->done);
    if (err != XIAOTAI_OK) {
        xiaotai_mem_free(ctx);
        return err;
    }
    xiaotai_task_t worker = {0};
    const xiaotai_task_config_t cfg = {
        .name = task_name,
        .entry = csi_core0_worker,
        .arg = ctx,
        .stack_bytes = CORE0_HELPER_STACK_BYTES,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = CORE0_HELPER_PRIORITY,
        .core = 0,
    };
    err = xiaotai_task_create(&cfg, &worker);
    if (err != XIAOTAI_OK) {
        xiaotai_signal_deinit(&ctx->done);
        xiaotai_mem_free(ctx);
        return err;
    }
    (void)xiaotai_signal_take(&ctx->done, XIAOTAI_WAIT_FOREVER);
    xiaotai_signal_deinit(&ctx->done);
    err = ctx->err;
    xiaotai_mem_free(ctx);
    return err;
}

static xiaotai_err_t hold_dma_clock_work(void *arg)
{
    csi_t *c = (csi_t *)arg;
    if (c->dma_guard) return XIAOTAI_OK;
    const dw_gdma_channel_alloc_config_t guard = {
        .src = {.block_transfer_type = DW_GDMA_BLOCK_TRANSFER_CONTIGUOUS, .role = DW_GDMA_ROLE_MEM,
                .handshake_type = DW_GDMA_HANDSHAKE_SW, .num_outstanding_requests = 1},
        .dst = {.block_transfer_type = DW_GDMA_BLOCK_TRANSFER_CONTIGUOUS, .role = DW_GDMA_ROLE_MEM,
                .handshake_type = DW_GDMA_HANDSHAKE_SW, .num_outstanding_requests = 1},
        .flow_controller = DW_GDMA_FLOW_CTRL_SELF,
    };
    dw_gdma_channel_handle_t chan = NULL;
    if (dw_gdma_new_channel(&guard, &chan) != ESP_OK || !chan) return XIAOTAI_FAIL;
    c->dma_guard = chan;
    return XIAOTAI_OK;
}

/* Keeps the CSI DMA group's clock on for the whole run: destroying its last
 * channel drops the clock before the interrupt is freed (2.x finding, still so
 * in ESP-IDF 6.x), and an interrupt could then read a gated status. */
static xiaotai_err_t hold_dma_clock(csi_t *c)
{
    if (c->dma_guard) return XIAOTAI_OK;
    return run_on_core0("csi_dma_guard", hold_dma_clock_work, c);
}

static xiaotai_err_t start_video(csi_t *c)
{
    if (c->video_ready) return XIAOTAI_OK;
    i2c_master_bus_handle_t bus = xiaotai_i2c_bus_native(c->config.sccb);
    if (!bus) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_err_t err = hold_dma_clock(c);
    if (err != XIAOTAI_OK) return err;
    const uint32_t hz = c->config.sccb_hz ? c->config.sccb_hz : 100000U;
    if (!c->sensor) {
        void *dev = NULL;
        if (xiaotai_i2c_bus_esp_add_device(c->config.sccb, c->config.sensor_address, hz, &dev) != XIAOTAI_OK) {
            return XIAOTAI_FAIL;
        }
        c->sensor = (i2c_master_dev_handle_t)dev;
    }
    const esp_video_init_csi_config_t csi = {
        .sccb_config = {.init_sccb = false, .i2c_handle = bus, .freq = hz}, .reset_pin = -1, .pwdn_pin = -1,
    };
    const esp_video_init_config_t video = {.csi = &csi};
    if (xiaotai_i2c_bus_esp_lock(c->config.sccb) != XIAOTAI_OK) return XIAOTAI_ERR_TIMEOUT;
    const esp_err_t init_err = esp_video_init(&video);
    xiaotai_i2c_bus_esp_unlock(c->config.sccb);
    if (init_err != ESP_OK) return XIAOTAI_ERR_NOT_FOUND;
    c->video_ready = true;
    return XIAOTAI_OK;
}

static xiaotai_err_t csi_power(void *self, bool enabled)
{
    csi_t *c = self;
    if (!enabled) {
        if (c->fd >= 0) return XIAOTAI_ERR_INVALID_STATE;
        c->powered = false;
        return XIAOTAI_OK;
    }
    xiaotai_err_t err = start_video(c);
    if (err == XIAOTAI_OK && c->config.sensor_id_reg) {
        uint8_t hi = 0, lo = 0;
        err = sccb_read(c, c->config.sensor_id_reg, &hi);
        if (err == XIAOTAI_OK) err = sccb_read(c, (uint16_t)(c->config.sensor_id_reg + 1U), &lo);
        if (err == XIAOTAI_OK) {
            c->sensor_id = (uint16_t)(hi << 8 | lo);
            if (c->sensor_id != c->config.sensor_id) err = XIAOTAI_ERR_NOT_SUPPORTED;
        }
    }
    c->last_error = err;
    c->powered = err == XIAOTAI_OK;
    return err;
}

static xiaotai_err_t park(csi_t *c)
{
    if (c->fd < 0) return XIAOTAI_OK;
    const xiaotai_err_t lock_err = xiaotai_i2c_bus_esp_lock(c->config.sccb);
    if (lock_err != XIAOTAI_OK) return lock_err;
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    (void)ioctl(c->fd, VIDIOC_STREAMOFF, &type);
    xiaotai_i2c_bus_esp_unlock(c->config.sccb);
    struct v4l2_requestbuffers none = {.count = 0, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_USERPTR};
    (void)ioctl(c->fd, VIDIOC_REQBUFS, &none);
    (void)close(c->fd);
    c->fd = -1;
    c->loan = -1;
    c->queue_faulted = false;
    return XIAOTAI_OK;
}

static xiaotai_err_t queue(csi_t *c, unsigned index)
{
    struct v4l2_buffer buf = {.index = index, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_USERPTR,
                              .m.userptr = (unsigned long)(uintptr_t)c->pool[index], .length = c->capacity};
    return ioctl(c->fd, VIDIOC_QBUF, &buf) == 0 ? XIAOTAI_OK : ioctl_error(c);
}

static xiaotai_err_t streamon_work(void *arg)
{
    csi_t *c = (csi_t *)arg;
    if (xiaotai_i2c_bus_esp_lock(c->config.sccb) != XIAOTAI_OK) return XIAOTAI_ERR_TIMEOUT;
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    const int rc = ioctl(c->fd, VIDIOC_STREAMON, &type);
    const int err = rc == 0 ? 0 : errno;
    xiaotai_i2c_bus_esp_unlock(c->config.sccb);
    if (rc != 0) {
        c->last_errno = err;
        return v4l_error(err);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t streamon_on_core0(csi_t *c)
{
    return run_on_core0("csi_streamon", streamon_work, c);
}

static xiaotai_err_t open_stream(csi_t *c)
{
    c->fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    if (c->fd < 0) return ioctl_error(c);
    struct v4l2_capability capability = {0};
    if (ioctl(c->fd, VIDIOC_QUERYCAP, &capability) != 0) return ioctl_error(c);
    struct timeval no_wait = {0};
    if (ioctl(c->fd, VIDIOC_S_DQBUF_TIMEOUT, &no_wait) != 0) return ioctl_error(c);

    struct v4l2_format format = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    if (ioctl(c->fd, VIDIOC_G_FMT, &format) != 0) return ioctl_error(c);
    struct v4l2_pix_format *pix = &format.fmt.pix;
    if (pix->pixelformat != V4L2_PIX_FMT_YUV420 || pix->width != c->config.width ||
        pix->height != c->config.height) {
        struct v4l2_format wanted = {
            .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
            .fmt.pix = {.width = c->config.width, .height = c->config.height, .pixelformat = V4L2_PIX_FMT_YUV420,
                        .field = V4L2_FIELD_NONE},
        };
        if (xiaotai_i2c_bus_esp_lock(c->config.sccb) != XIAOTAI_OK) return XIAOTAI_ERR_TIMEOUT;
        const int fmt_rc = ioctl(c->fd, VIDIOC_S_FMT, &wanted);
        xiaotai_i2c_bus_esp_unlock(c->config.sccb);
        if (fmt_rc != 0) return ioctl_error(c);
        if (ioctl(c->fd, VIDIOC_G_FMT, &format) != 0) return ioctl_error(c);
        if (pix->pixelformat != V4L2_PIX_FMT_YUV420 || pix->width != c->config.width ||
            pix->height != c->config.height)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    c->image_bytes = pix->sizeimage ? pix->sizeimage : (size_t)c->config.width * 3U * (c->config.height / 2U);
    /* No VIDIOC_S_PARM: the sensor mode fixes the rate and esp_video refuses
     * the request with an error log (config.fps is only reported). */

    for (size_t i = 0; i < c->config.setup_count; ++i) {
        const xiaotai_camera_csi_reg_t *change = &c->config.setup[i];
        uint8_t value = 0;
        xiaotai_err_t err = change->mask == 0xFF ? XIAOTAI_OK : sccb_read(c, change->reg, &value);
        if (err == XIAOTAI_OK) err = sccb_write(c, change->reg, (uint8_t)((value & ~change->mask) | (change->value & change->mask)));
        if (err != XIAOTAI_OK) return err;
    }

    const unsigned wanted = c->config.buffers ? c->config.buffers : 3U;
    struct v4l2_requestbuffers request = {
        .count = wanted > MAX_BUFFERS ? MAX_BUFFERS : wanted, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
        .memory = V4L2_MEMORY_USERPTR};
    if (ioctl(c->fd, VIDIOC_REQBUFS, &request) != 0) return ioctl_error(c);
    if (!request.count || request.count > MAX_BUFFERS) return XIAOTAI_ERR_INVALID_SIZE;
    size_t need = c->image_bytes;
    for (unsigned i = 0; i < request.count; ++i) {
        struct v4l2_buffer buf = {.index = i, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_USERPTR};
        if (ioctl(c->fd, VIDIOC_QUERYBUF, &buf) != 0) return ioctl_error(c);
        if (buf.length > need) need = buf.length;
    }
    if (!c->alignment) {
        size_t alignment = 0;
        if (esp_cache_get_alignment(MALLOC_CAP_SPIRAM, &alignment) != ESP_OK) return XIAOTAI_FAIL;
        c->alignment = alignment < 64U ? 64U : alignment;
    }
    need = (need + c->alignment - 1U) / c->alignment * c->alignment;
    if (c->capacity && c->capacity < need) return XIAOTAI_ERR_INVALID_SIZE;
    if (!c->capacity) c->capacity = need;
    for (unsigned i = 0; i < request.count; ++i) {
        if (!c->pool[i]) c->pool[i] = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, c->alignment, c->capacity);
        if (!c->pool[i]) return XIAOTAI_ERR_NO_MEM;
        const xiaotai_err_t err = queue(c, i);
        if (err != XIAOTAI_OK) return err;
    }
    c->buffers = request.count;
    return streamon_on_core0(c);
}

static xiaotai_err_t csi_open(void *self, const xiaotai_camera_mode_t *mode)
{
    csi_t *c = self;
    if (!mode) return XIAOTAI_ERR_INVALID_ARG;
    if (c->fd >= 0) return XIAOTAI_ERR_INVALID_STATE;
    if (!c->powered) return XIAOTAI_ERR_INVALID_STATE;
    if (mode->width != c->config.width || mode->height != c->config.height ||
        mode->format != XIAOTAI_CAMERA_YUV420_PAIRED)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    ++c->opens;
    c->last_errno = 0;
    c->last_error = open_stream(c);
    if (c->last_error != XIAOTAI_OK) (void)park(c);
    return c->last_error;
}

static xiaotai_err_t csi_close(void *self)
{
    csi_t *c = self;
    if (c->loan >= 0) return XIAOTAI_ERR_INVALID_STATE;
    return park(c);
}

/* Ownership may be uncertain, even for the candidate already dequeued.
 * Retire the entire queue until close() resets it with STREAMOFF/REQBUFS(0).
 * Never retry a possibly accepted QBUF or wait for the SCCB lock in borrow(). */
static xiaotai_err_t capture_fault(csi_t *c, xiaotai_err_t err)
{
    c->queue_faulted = true;
    ++c->errors;
    /* The media worker treats these two codes as an empty poll. */
    c->last_error = err == XIAOTAI_ERR_NOT_FOUND || err == XIAOTAI_ERR_TIMEOUT ? XIAOTAI_FAIL : err;
    return c->last_error;
}

static xiaotai_err_t requeue(csi_t *c, unsigned index)
{
    const xiaotai_err_t err = queue(c, index);
    return err == XIAOTAI_OK ? err : capture_fault(c, err);
}

static xiaotai_err_t csi_borrow(void *self, xiaotai_camera_frame_t *frame)
{
    csi_t *c = self;
    if (!frame) return XIAOTAI_ERR_INVALID_ARG;
    if (c->fd < 0 || c->loan >= 0 || c->queue_faulted) return XIAOTAI_ERR_INVALID_STATE;
    struct v4l2_buffer newest = {0};
    bool have = false;
    uint32_t dropped = 0;
    for (unsigned tries = 0; tries <= c->buffers; ++tries) {
        struct v4l2_buffer buf = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_USERPTR};
        if (ioctl(c->fd, VIDIOC_DQBUF, &buf) != 0) {
            const int error = errno;
            if (error == EAGAIN || error == ETIMEDOUT) break;
            c->last_errno = error;
            return capture_fault(c, v4l_error(error));
        }
        if (buf.index >= c->buffers) {
            c->last_errno = 0;
            return capture_fault(c, XIAOTAI_ERR_INVALID_RESPONSE);
        }
        if (buf.flags & V4L2_BUF_FLAG_ERROR) {
            ++c->errors;
            const xiaotai_err_t err = requeue(c, buf.index);
            if (err != XIAOTAI_OK) return err;
            continue;
        }
        if (have) {
            const xiaotai_err_t err = requeue(c, newest.index);
            if (err != XIAOTAI_OK) return err;
            ++dropped;
        }
        newest = buf;
        have = true;
    }
    if (!have) return XIAOTAI_ERR_NOT_FOUND;
    c->loan = (int)newest.index;
    c->skipped += dropped;
    ++c->frames;
    int64_t us = 0;
    if (newest.timestamp.tv_sec >= 0 && newest.timestamp.tv_usec >= 0)
        us = (int64_t)newest.timestamp.tv_sec * 1000000 + newest.timestamp.tv_usec;
    *frame = (xiaotai_camera_frame_t){
        .data = c->pool[newest.index], .size = newest.bytesused ? newest.bytesused : c->image_bytes,
        .width = c->config.width, .height = c->config.height, .rows = c->config.height,
        .format = XIAOTAI_CAMERA_YUV420_PAIRED, .captured_us = us, .sequence = newest.sequence,
        .skipped = dropped};
    return XIAOTAI_OK;
}

static xiaotai_err_t csi_release(void *self, xiaotai_camera_frame_t *frame)
{
    csi_t *c = self;
    if (!frame || c->loan < 0 || frame->data != c->pool[c->loan]) return XIAOTAI_ERR_INVALID_ARG;
    const unsigned index = (unsigned)c->loan;
    c->loan = -1;
    frame->data = NULL;
    return requeue(c, index);
}

xiaotai_err_t xiaotai_camera_csi_create(const xiaotai_camera_csi_config_t *config, const xiaotai_camera_t **camera)
{
    if (camera) *camera = NULL;
    if (!config || !camera || !config->sccb || !config->width || !config->height ||
        (config->setup_count && !config->setup))
        return XIAOTAI_ERR_INVALID_ARG;
    if (s_created) return XIAOTAI_ERR_INVALID_STATE;
    csi_t *c = &s_csi;
    memset(c, 0, sizeof(*c));
    c->config = *config;
    c->fd = -1;
    c->loan = -1;
    c->part = (xiaotai_camera_t){
        .desc = {.formats = XIAOTAI_CAMERA_YUV420_PAIRED, .max_width = config->width, .max_height = config->height,
                 .min_width = config->width, .min_height = config->height, .max_fps = config->fps,
                 .rotation = config->rotation},
        .set_power = csi_power, .open = csi_open, .close = csi_close, .borrow = csi_borrow,
        .release = csi_release, .self = c};
    s_created = true;
    *camera = &c->part;
    return XIAOTAI_OK;
}

void xiaotai_camera_csi_report(const xiaotai_camera_t *camera, xiaotai_hal_write_fn_t write, void *ctx)
{
    if (!camera || !write) return;
    const csi_t *c = camera->self;
    char line[200];
    snprintf(line, sizeof(line),
             "camera csi sensor 0x%02x id 0x%04x, %ux%u yuv420: %s, %s (opens %u, last 0x%x errno %d), "
             "%u frames, %u skipped, %u errors, %u buffers of %u bytes",
             (unsigned)c->config.sensor_address, (unsigned)c->sensor_id, (unsigned)c->config.width,
             (unsigned)c->config.height, c->video_ready ? "video ready" : "video not started",
             c->queue_faulted ? "close required" : c->fd >= 0 ? "streaming" : "stopped",
             (unsigned)c->opens, (unsigned)c->last_error, c->last_errno,
             (unsigned)c->frames, (unsigned)c->skipped, (unsigned)c->errors, (unsigned)c->buffers,
             (unsigned)c->capacity);
    write(ctx, line);
}
