// SPDX-License-Identifier: MIT
/* One shared DW-GDMA interrupt group with DSI. Attach and retire on Core 0.
 * The guard outlives every stream and prevents a late IRQ reading gated status. */
#include "csi_internal.h"
#include "xiaotai/port/os.h"
#include "sdkconfig.h"
#include <errno.h>
#include <fcntl.h>
#include <stdatomic.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#include <unistd.h>
#include "esp_private/dw_gdma.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_video_ioctl.h"
#include "linux/videodev2.h"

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

static struct {
    uint32_t port;
    dw_gdma_channel_handle_t dma_guard;
    int fd;
    bool slots, running;
} device = {.fd = -1};

typedef xiaotai_err_t (*csi_core0_fn_t)(void *arg);

/* Use the task notification as the request semaphore. Only the dispatcher
 * owns pending, including after a timeout. The worker consumes req once. */
static struct {
    xiaotai_task_t task;
    xiaotai_signal_t done;
    _Atomic(csi_core0_fn_t) req;
    csi_core0_fn_t pending;
    xiaotai_err_t err;
    bool ready;
} worker;

static void csi_core0_worker(void *arg)
{
    (void)arg;
    for (;;) {
        if (!xiaotai_task_wait_notify(UINT32_MAX)) continue;
        csi_core0_fn_t fn = atomic_exchange(&worker.req, NULL);
        if (!fn) continue;
        worker.err = fn(NULL);
        xiaotai_signal_give(&worker.done);
    }
}

static int start_worker(void)
{
    if (worker.ready) return XIAOTAI_OK;
    int err = xiaotai_signal_init(&worker.done);
    if (err) return err;
    const xiaotai_task_config_t cfg = {
        .name = "csi_core0", .entry = csi_core0_worker, .core = 0,
        .stack_bytes = CORE0_HELPER_STACK_BYTES, .stack = XIAOTAI_MEM_INTERNAL,
        .priority = CORE0_HELPER_PRIORITY,
    };
    err = xiaotai_task_create(&cfg, &worker.task);
    if (err) xiaotai_signal_deinit(&worker.done);
    else worker.ready = true;
    return err;
}

static bool csi_pinned_to_core0(void)
{
#if CSI_SINGLE_CORE
    return true;
#else
    return xTaskGetCoreID(NULL) == 0;
#endif
}

static int shutdown_device(void *arg);

static int dispatch(csi_core0_fn_t fn, uint32_t ms)
{
    int64_t begin = xiaotai_time_us();
    if (worker.pending) {
        /* Only a retry may collect this result. Even fd is worker-owned
         * until done, so never inspect it while a close is outstanding. */
        if (worker.pending != fn) return XIAOTAI_ERR_BUSY;
    } else {
        if (fn == shutdown_device && device.fd < 0) return XIAOTAI_OK;
        if (ms == UINT32_MAX && csi_pinned_to_core0()) return fn(NULL);
        int err = start_worker();
        if (err) return err;
        worker.pending = fn;
        atomic_store(&worker.req, fn);
        xiaotai_task_notify(&worker.task);
    }
    if (ms != UINT32_MAX) {
        uint64_t elapsed = (xiaotai_time_us() - begin) / 1000;
        ms = elapsed < ms ? ms - (uint32_t)elapsed : 0;
    }
    if (!xiaotai_signal_take(&worker.done, ms)) return XIAOTAI_ERR_TIMEOUT;
    worker.pending = NULL;
    return worker.err;
}

static int run_on_core0(csi_core0_fn_t fn, uint32_t ms)
{
    static atomic_flag submitting = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&submitting)) return XIAOTAI_ERR_BUSY;
    int err = dispatch(fn, ms);
    atomic_flag_clear(&submitting);
    return err;
}

static xiaotai_err_t hold_dma_clock_work(void *arg)
{
    (void)arg;
    if (device.dma_guard) return XIAOTAI_OK;
    const dw_gdma_channel_alloc_config_t guard = {
        .src = {.block_transfer_type = DW_GDMA_BLOCK_TRANSFER_CONTIGUOUS, .role = DW_GDMA_ROLE_MEM,
                .handshake_type = DW_GDMA_HANDSHAKE_SW, .num_outstanding_requests = 1},
        .dst = {.block_transfer_type = DW_GDMA_BLOCK_TRANSFER_CONTIGUOUS, .role = DW_GDMA_ROLE_MEM,
                .handshake_type = DW_GDMA_HANDSHAKE_SW, .num_outstanding_requests = 1},
        .flow_controller = DW_GDMA_FLOW_CTRL_SELF,
    };
    dw_gdma_channel_handle_t chan = NULL;
    if (dw_gdma_new_channel(&guard, &chan) != ESP_OK || !chan) return XIAOTAI_FAIL;
    device.dma_guard = chan;
    return XIAOTAI_OK;
}

int csi_device_prepare(uint32_t port, uint32_t hz, bool bind)
{
    void *bus = NULL;
    int err = csi_bus_lock(port, &bus);
    if (err) return err;
    if (hz != 100000 && hz != 400000) err = XIAOTAI_ERR_NOT_SUPPORTED;
    if (!bind || err) {
        csi_bus_unlock(port, false);
        return err;
    }
    if (!device.dma_guard)
        err = run_on_core0(hold_dma_clock_work, UINT32_MAX);
    if (!err) {
        const esp_video_init_csi_config_t csi = {
            .sccb_config = {.init_sccb = false, .i2c_handle = bus, .freq = hz},
            .reset_pin = -1, .pwdn_pin = -1};
        const esp_video_init_config_t video = {.csi = &csi};
        esp_err_t result = esp_video_init(&video);
        if (result == ESP_ERR_NO_MEM) err = XIAOTAI_ERR_NO_MEM;
        else if (result != ESP_OK) err = XIAOTAI_ERR_INVALID_RESPONSE;
    }
    if (!err) device.port = port;
    csi_bus_unlock(port, !err);
    return err;
}

static int device_error(void)
{
    if (errno == ENOMEM) return XIAOTAI_ERR_NO_MEM;
    if (errno == ENODEV || errno == ENOENT || errno == ENXIO) return XIAOTAI_ERR_INVALID_RESPONSE;
    return XIAOTAI_FAIL;
}

static int queue_error(void)
{
    if (errno == ENOMEM) return XIAOTAI_ERR_NO_MEM;
    if (errno == EBUSY || errno == EBADF) return XIAOTAI_ERR_INVALID_STATE;
    return XIAOTAI_FAIL;
}

static int mode_error(void)
{
    if (errno == EINVAL || errno == ENOTSUP || errno == ESRCH || errno == ENOTTY)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    return device_error();
}

static int select_mode(const xiaotai_stream_config_t *c, const xiaotai_camera_csi_options_t *a,
                       csi_pool_t *pool)
{
    device.fd = open(ESP_VIDEO_MIPI_CSI_DEVICE_NAME, O_RDONLY);
    if (device.fd < 0) return device_error();
    struct v4l2_capability caps = {0};
    struct timeval poll = {0};
    if (ioctl(device.fd, VIDIOC_QUERYCAP, &caps) ||
        ioctl(device.fd, VIDIOC_S_DQBUF_TIMEOUT, &poll)) return device_error();

    struct v4l2_format fmt = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE};
    if (ioctl(device.fd, VIDIOC_G_FMT, &fmt)) return mode_error();
    struct v4l2_pix_format *pix = &fmt.fmt.pix;
    if (pix->pixelformat != V4L2_PIX_FMT_YUV420 || pix->width != c->width || pix->height != c->height) {
        *pix = (struct v4l2_pix_format){.width = c->width, .height = c->height,
            .pixelformat = V4L2_PIX_FMT_YUV420, .field = V4L2_FIELD_NONE};
        if (ioctl(device.fd, VIDIOC_S_FMT, &fmt) || ioctl(device.fd, VIDIOC_G_FMT, &fmt))
            return mode_error();
    }
    esp_cam_sensor_format_t sensor = {0};
    if (ioctl(device.fd, VIDIOC_G_SENSOR_FMT, &sensor)) return mode_error();
    /* This fixed mode has no exact microsecond or orientation control
     * guarantee. Never silently substitute an approximate V4L2 setting. */
    if (pix->pixelformat != V4L2_PIX_FMT_YUV420 || pix->width != c->width || pix->height != c->height ||
        (pix->bytesperline && pix->bytesperline != c->width / 2U * 3U) ||
        sensor.width != c->width || sensor.height != c->height || sensor.fps != a->fps ||
        a->flip || a->mirror || a->exposure_us) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!xiaotai_mem_has_external()) return XIAOTAI_ERR_NOT_SUPPORTED;
    pool->minimum = pix->sizeimage;
    return XIAOTAI_OK;
}

int csi_device_open(const xiaotai_stream_config_t *c, const xiaotai_camera_csi_options_t *a,
                    csi_pool_t *pool)
{
    void *bus = NULL;
    int err = csi_bus_lock(device.port, &bus);
    if (err) return err;
    err = select_mode(c, a, pool);
    csi_bus_unlock(device.port, false);
    if (err) return err;
    struct v4l2_requestbuffers req = {.count = a->buffers, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
                                      .memory = V4L2_MEMORY_USERPTR};
    if (ioctl(device.fd, VIDIOC_REQBUFS, &req)) return device_error();
    device.slots = true;
    if (!req.count || req.count > a->buffers) return XIAOTAI_ERR_INVALID_SIZE;
    pool->count = req.count;
    for (uint32_t i = 0; i < req.count; ++i) {
        struct v4l2_buffer b = {.index = i, .type = req.type, .memory = req.memory};
        if (ioctl(device.fd, VIDIOC_QUERYBUF, &b)) return device_error();
        if (b.length > pool->minimum) pool->minimum = b.length;
    }
    return XIAOTAI_OK;
}

bool csi_device_memory(const void *ptr) { return xiaotai_mem_is_external(ptr); }

int csi_device_queue(uint32_t i, uint8_t *data, uint32_t capacity)
{
    struct v4l2_buffer b = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_USERPTR,
        .index = i, .m.userptr = (unsigned long)(uintptr_t)data, .length = capacity};
    return ioctl(device.fd, VIDIOC_QBUF, &b) ? queue_error() : XIAOTAI_OK;
}

static int streamon(void *arg)
{
    (void)arg;
    void *bus = NULL;
    int err = csi_bus_lock(device.port, &bus);
    if (err) return err;
    int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (ioctl(device.fd, VIDIOC_STREAMON, &type)) err = queue_error();
    else device.running = true;
    csi_bus_unlock(device.port, false);
    return err;
}

int csi_device_start(void) { return run_on_core0(streamon, UINT32_MAX); }

int csi_device_poll(csi_completion_t *done)
{
    struct v4l2_buffer b = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_USERPTR};
    if (ioctl(device.fd, VIDIOC_DQBUF, &b))
        return errno == EAGAIN || errno == ETIMEDOUT ? XIAOTAI_ERR_TIMEOUT : queue_error();
    *done = (csi_completion_t){.index = b.index, .sequence = b.sequence, .bytes = b.bytesused,
        .address = b.m.userptr, .bad = (b.flags & V4L2_BUF_FLAG_ERROR) != 0};
    if (b.timestamp.tv_sec >= 0 && b.timestamp.tv_usec >= 0 && b.timestamp.tv_usec < 1000000)
        done->timestamp = (uint64_t)b.timestamp.tv_sec * 1000000U + b.timestamp.tv_usec;
    return XIAOTAI_OK;
}

static int shutdown_device(void *arg)
{
    (void)arg;
    void *bus = NULL;
    int err = csi_bus_lock(device.port, &bus);
    if (err) return err;
    if (device.running) {
        int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (ioctl(device.fd, VIDIOC_STREAMOFF, &type)) err = queue_error();
        else device.running = false;
    }
    if (!err && device.slots) {
        struct v4l2_requestbuffers none = {.type = V4L2_BUF_TYPE_VIDEO_CAPTURE,
                                           .memory = V4L2_MEMORY_USERPTR};
        if (ioctl(device.fd, VIDIOC_REQBUFS, &none)) err = queue_error();
        else device.slots = false;
    }
    if (!err) {
        if (close(device.fd)) err = device_error();
        else device.fd = -1;
    }
    csi_bus_unlock(device.port, false);
    return err;
}

int csi_device_close(uint32_t ms)
{
    return run_on_core0(shutdown_device, ms);
}
