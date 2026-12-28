// SPDX-License-Identifier: MIT
/* Host regression tests for hal/drivers/camera/esp-idf/camera_csi.c:
 * verifies DW-GDMA clock guard (hold_dma_clock) and VIDIOC_STREAMON Core-0
 * affinity dispatch, internal-RAM allocation of the completion context/signal,
 * synchronous fast path on Core 0 / single-core targets, and leak-free error
 * rollback, plus capture queue ownership across faults and reopen.
 * Compiled twice: dual-core (default) and single-core
 * (-DportNUM_PROCESSORS=1). */
#define CAMERA_CSI_TEST_NO_SYSCALL_REDIRECT 1
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "cache_mock.h"
#include "esp_private/dw_gdma.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_video_ioctl.h"
#include "i2c_bus_esp.h"
#include "linux/videodev2.h"
#include "xiaotai/drivers/camera_csi.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

struct tskTaskControlBlock;
int xTaskGetCoreID(struct tskTaskControlBlock *task);

#define TSK_NO_AFFINITY 0x7FFFFFFF

typedef struct {
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool given;
    bool inited;
} test_signal_t;

_Static_assert(sizeof(test_signal_t) <= sizeof(xiaotai_signal_t), "test_signal_t too large");

typedef struct {
    xiaotai_task_fn_t entry;
    void *arg;
} test_worker_arg_t;

typedef struct {
    void *ptr;
    xiaotai_mem_kind_t kind;
} mem_record_t;

typedef struct {
    unsigned index, flags;
} completion_t;

static int s_bus_token;
static int s_dev_token;
static int s_dma_token;
static xiaotai_i2c_bus_t *const s_sccb = (xiaotai_i2c_bus_t *)(void *)&s_bus_token;

static struct {
    pthread_mutex_t lock;
    int current_core_affinity;
    unsigned core_id_queries;

    unsigned task_creates;
    int last_task_core;
    xiaotai_mem_kind_t last_task_stack;
    uint32_t last_task_stack_bytes;
    char last_task_name[32];
    xiaotai_err_t task_create_err;

    int signals_live;
    xiaotai_err_t signal_init_err;

    mem_record_t allocs[64];
    size_t alloc_count;
    int internal_live;
    int bulk_live;
    bool fail_next_internal_calloc;

    unsigned dma_new_calls;
    pthread_t dma_new_thread;
    esp_err_t dma_new_err;
    bool dma_return_null;
    int dma_live;

    unsigned video_init_calls;
    esp_err_t video_init_err;
    int i2c_lock_depth;
    xiaotai_err_t i2c_lock_err;

    int fd_open;
    unsigned opens;
    unsigned closes;
    unsigned streamon_calls;
    pthread_t streamon_thread;
    int streamon_errno;
    unsigned streamoff_calls;
    unsigned reqbufs_zero_calls;
    unsigned slot_limit, slots, queued, dq_calls, q_calls, q_index;
    completion_t ready[3];
    unsigned ready_count;
    int poll_errno, q_errno;
    uint32_t width;
    uint32_t height;
} s = {.lock = PTHREAD_MUTEX_INITIALIZER};

/* ----------------------------------------------------- mock FreeRTOS & OS */

int xTaskGetCoreID(struct tskTaskControlBlock *task)
{
    assert(task == NULL);
    pthread_mutex_lock(&s.lock);
    ++s.core_id_queries;
    const int affinity = s.current_core_affinity;
    pthread_mutex_unlock(&s.lock);
    return affinity;
}

static void record_alloc(void *ptr, xiaotai_mem_kind_t kind)
{
    pthread_mutex_lock(&s.lock);
    assert(s.alloc_count < sizeof(s.allocs) / sizeof(s.allocs[0]));
    s.allocs[s.alloc_count++] = (mem_record_t){.ptr = ptr, .kind = kind};
    if (kind == XIAOTAI_MEM_INTERNAL) ++s.internal_live;
    else if (kind == XIAOTAI_MEM_BULK) ++s.bulk_live;
    pthread_mutex_unlock(&s.lock);
}

static void *checked_aligned_alloc(size_t alignment, size_t size)
{
    void *ptr = NULL;
    if (posix_memalign(&ptr, alignment < sizeof(void *) ? sizeof(void *) : alignment, size ? size : 1) != 0)
        return NULL;
    memset(ptr, 0, size);
    return ptr;
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    pthread_mutex_lock(&s.lock);
    if (kind == XIAOTAI_MEM_INTERNAL && s.fail_next_internal_calloc) {
        s.fail_next_internal_calloc = false;
        pthread_mutex_unlock(&s.lock);
        return NULL;
    }
    pthread_mutex_unlock(&s.lock);
    void *ptr = calloc(count, size);
    assert(ptr != NULL);
    record_alloc(ptr, kind);
    return ptr;
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    if (kind == XIAOTAI_MEM_BULK) assert(alignment >= cache.limit);
    void *ptr = checked_aligned_alloc(alignment, size);
    assert(ptr != NULL);
    record_alloc(ptr, kind);
    return ptr;
}

void xiaotai_mem_free(void *ptr)
{
    if (!ptr) return;
    pthread_mutex_lock(&s.lock);
    bool found = false;
    for (size_t i = 0; i < s.alloc_count; ++i) {
        if (s.allocs[i].ptr == ptr) {
            if (s.allocs[i].kind == XIAOTAI_MEM_INTERNAL) --s.internal_live;
            else if (s.allocs[i].kind == XIAOTAI_MEM_BULK) --s.bulk_live;
            s.allocs[i] = s.allocs[--s.alloc_count];
            found = true;
            break;
        }
    }
    pthread_mutex_unlock(&s.lock);
    assert(found);
    free(ptr);
}

static bool is_bulk_allocation(const void *ptr)
{
    pthread_mutex_lock(&s.lock);
    for (size_t i = 0; i < s.alloc_count; ++i) {
        if (s.allocs[i].kind == XIAOTAI_MEM_BULK && ptr == s.allocs[i].ptr) {
            pthread_mutex_unlock(&s.lock);
            return true;
        }
    }
    pthread_mutex_unlock(&s.lock);
    return false;
}

static bool is_internal_allocation_range(const void *ptr)
{
    const uintptr_t addr = (uintptr_t)ptr;
    pthread_mutex_lock(&s.lock);
    for (size_t i = 0; i < s.alloc_count; ++i) {
        if (s.allocs[i].kind == XIAOTAI_MEM_INTERNAL) {
            const uintptr_t base = (uintptr_t)s.allocs[i].ptr;
            if (addr >= base && addr < base + 512U) {
                pthread_mutex_unlock(&s.lock);
                return true;
            }
        }
    }
    pthread_mutex_unlock(&s.lock);
    return false;
}

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *signal)
{
    assert(signal != NULL);
    /* Completion signals for Core-0 workers must strictly reside in internal
     * RAM (never XIAOTAI_MEM_BULK and never an unverified caller stack). */
    assert(!is_bulk_allocation(signal));
    assert(is_internal_allocation_range(signal));
    pthread_mutex_lock(&s.lock);
    const xiaotai_err_t err = s.signal_init_err;
    if (err == XIAOTAI_OK) ++s.signals_live;
    pthread_mutex_unlock(&s.lock);
    if (err != XIAOTAI_OK) return err;
    test_signal_t *sig = (test_signal_t *)(void *)signal;
    memset(sig, 0, sizeof(*sig));
    assert(pthread_mutex_init(&sig->mu, NULL) == 0);
    assert(pthread_cond_init(&sig->cv, NULL) == 0);
    sig->inited = true;
    return XIAOTAI_OK;
}

void xiaotai_signal_give(xiaotai_signal_t *signal)
{
    test_signal_t *sig = (test_signal_t *)(void *)signal;
    assert(sig && sig->inited);
    pthread_mutex_lock(&sig->mu);
    sig->given = true;
    pthread_cond_broadcast(&sig->cv);
    pthread_mutex_unlock(&sig->mu);
}

bool xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t timeout_ms)
{
    (void)timeout_ms;
    test_signal_t *sig = (test_signal_t *)(void *)signal;
    assert(sig && sig->inited);
    pthread_mutex_lock(&sig->mu);
    while (!sig->given) pthread_cond_wait(&sig->cv, &sig->mu);
    sig->given = false;
    pthread_mutex_unlock(&sig->mu);
    return true;
}

void xiaotai_signal_deinit(xiaotai_signal_t *signal)
{
    test_signal_t *sig = (test_signal_t *)(void *)signal;
    assert(sig && sig->inited);
    sig->inited = false;
    pthread_cond_destroy(&sig->cv);
    pthread_mutex_destroy(&sig->mu);
    pthread_mutex_lock(&s.lock);
    assert(s.signals_live > 0);
    --s.signals_live;
    pthread_mutex_unlock(&s.lock);
}

static void *worker_trampoline(void *raw)
{
    test_worker_arg_t *w = (test_worker_arg_t *)raw;
    xiaotai_task_fn_t fn = w->entry;
    void *arg = w->arg;
    free(w);
    fn(arg);
    return NULL;
}

xiaotai_err_t xiaotai_task_create(const xiaotai_task_config_t *config, xiaotai_task_t *task)
{
    assert(config && config->entry && config->name && task);
    assert(config->stack == XIAOTAI_MEM_INTERNAL);
    assert(config->stack_bytes > 0);
    assert(config->core == 0);
    pthread_mutex_lock(&s.lock);
    ++s.task_creates;
    s.last_task_core = config->core;
    s.last_task_stack = config->stack;
    s.last_task_stack_bytes = config->stack_bytes;
    snprintf(s.last_task_name, sizeof(s.last_task_name), "%s", config->name);
    const xiaotai_err_t err = s.task_create_err;
    pthread_mutex_unlock(&s.lock);
    if (err != XIAOTAI_OK) return err;

    test_worker_arg_t *w = (test_worker_arg_t *)malloc(sizeof(*w));
    assert(w != NULL);
    w->entry = config->entry;
    w->arg = config->arg;
    pthread_t th;
    assert(pthread_create(&th, NULL, worker_trampoline, w) == 0);
    assert(pthread_detach(th) == 0);
    return XIAOTAI_OK;
}

void xiaotai_task_exit(void)
{
    pthread_exit(NULL);
}

/* ----------------------------------------------------- mock IDF & V4L2 */

void *xiaotai_i2c_bus_native(xiaotai_i2c_bus_t *bus)
{
    return bus == s_sccb ? &s_bus_token : NULL;
}

xiaotai_err_t xiaotai_i2c_bus_esp_lock(xiaotai_i2c_bus_t *bus)
{
    assert(bus == s_sccb);
    pthread_mutex_lock(&s.lock);
    const xiaotai_err_t err = s.i2c_lock_err;
    if (err == XIAOTAI_OK) ++s.i2c_lock_depth;
    pthread_mutex_unlock(&s.lock);
    return err;
}

void xiaotai_i2c_bus_esp_unlock(xiaotai_i2c_bus_t *bus)
{
    assert(bus == s_sccb);
    pthread_mutex_lock(&s.lock);
    assert(s.i2c_lock_depth > 0);
    --s.i2c_lock_depth;
    pthread_mutex_unlock(&s.lock);
}

xiaotai_err_t xiaotai_i2c_bus_esp_add_device(xiaotai_i2c_bus_t *bus, uint8_t address, uint32_t hz, void **out_dev)
{
    (void)address;
    (void)hz;
    assert(bus == s_sccb && out_dev);
    *out_dev = &s_dev_token;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx, size_t tx_size,
                                           int timeout_ms)
{
    (void)tx;
    (void)tx_size;
    (void)timeout_ms;
    assert(bus == s_sccb && dev == &s_dev_token);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_i2c_bus_esp_transmit_receive(xiaotai_i2c_bus_t *bus, void *dev, const uint8_t *tx,
                                                   size_t tx_size, uint8_t *rx, size_t rx_size, int timeout_ms)
{
    (void)tx;
    (void)tx_size;
    (void)timeout_ms;
    assert(bus == s_sccb && dev == &s_dev_token);
    if (rx && rx_size) memset(rx, 0, rx_size);
    return XIAOTAI_OK;
}

esp_err_t dw_gdma_new_channel(const dw_gdma_channel_alloc_config_t *config, dw_gdma_channel_handle_t *ret_chan)
{
    assert(config && ret_chan);
    pthread_mutex_lock(&s.lock);
    ++s.dma_new_calls;
    s.dma_new_thread = pthread_self();
    const esp_err_t err = s.dma_new_err;
    const bool ret_null = s.dma_return_null;
    if (err == ESP_OK && !ret_null) ++s.dma_live;
    pthread_mutex_unlock(&s.lock);
    if (err != ESP_OK) return err;
    *ret_chan = ret_null ? NULL : (dw_gdma_channel_handle_t)&s_dma_token;
    return ESP_OK;
}

esp_err_t dw_gdma_del_channel(dw_gdma_channel_handle_t chan)
{
    assert(chan == (dw_gdma_channel_handle_t)&s_dma_token);
    pthread_mutex_lock(&s.lock);
    assert(s.dma_live > 0);
    --s.dma_live;
    pthread_mutex_unlock(&s.lock);
    return ESP_OK;
}

esp_err_t esp_video_init(const esp_video_init_config_t *config)
{
    assert(config && config->csi && config->csi->sccb_config.i2c_handle == &s_bus_token);
    pthread_mutex_lock(&s.lock);
    ++s.video_init_calls;
    const esp_err_t err = s.video_init_err;
    pthread_mutex_unlock(&s.lock);
    return err;
}

static bool external = true;
bool xiaotai_mem_has_external(void) { return external; }

int camera_csi_test_open(const char *path, int flags, ...)
{
    (void)flags;
    assert(strcmp(path, ESP_VIDEO_MIPI_CSI_DEVICE_NAME) == 0);
    pthread_mutex_lock(&s.lock);
    assert(s.fd_open == 0);
    s.fd_open = 42;
    ++s.opens;
    pthread_mutex_unlock(&s.lock);
    return 42;
}

int camera_csi_test_close(int fd)
{
    pthread_mutex_lock(&s.lock);
    assert(fd == 42 && s.fd_open == 42);
    s.fd_open = 0;
    ++s.closes;
    pthread_mutex_unlock(&s.lock);
    return 0;
}

int camera_csi_test_ioctl(int fd, unsigned long req, ...)
{
    assert(fd == 42);
    va_list ap;
    va_start(ap, req);
    void *arg = va_arg(ap, void *);
    va_end(ap);

    switch (req) {
    case VIDIOC_QUERYCAP:
    case VIDIOC_S_DQBUF_TIMEOUT:
    case VIDIOC_S_FMT:
        return 0;
    case VIDIOC_QBUF: {
        const struct v4l2_buffer *buf = arg;
        assert(buf->index < s.slots && !(s.queued & (1U << buf->index)));
        s.q_index = buf->index;
        ++s.q_calls;
        if (s.q_errno) {
            errno = s.q_errno;
            return -1;
        }
        s.queued |= 1U << buf->index;
        return 0;
    }
    case VIDIOC_DQBUF: {
        struct v4l2_buffer *buf = arg;
        const unsigned pos = s.dq_calls++;
        if (pos >= s.ready_count) {
            errno = s.poll_errno ? s.poll_errno : EAGAIN;
            return -1;
        }
        buf->index = s.ready[pos].index;
        buf->flags = s.ready[pos].flags;
        buf->sequence = pos + 1U;
        if (buf->index < s.slots) {
            assert(s.queued & (1U << buf->index));
            s.queued &= ~(1U << buf->index);
        }
        return 0;
    }
    case VIDIOC_G_FMT: {
        struct v4l2_format *fmt = (struct v4l2_format *)arg;
        fmt->fmt.pix.width = s.width;
        fmt->fmt.pix.height = s.height;
        fmt->fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
        fmt->fmt.pix.field = V4L2_FIELD_NONE;
        fmt->fmt.pix.sizeimage = s.width * s.height * 3U / 2U;
        return 0;
    }
    case VIDIOC_REQBUFS: {
        struct v4l2_requestbuffers *rb = (struct v4l2_requestbuffers *)arg;
        assert(s.queued == 0);
        if (s.slot_limit && rb->count > s.slot_limit) rb->count = s.slot_limit;
        s.slots = rb->count;
        if (rb->count == 0) {
            pthread_mutex_lock(&s.lock);
            ++s.reqbufs_zero_calls;
            pthread_mutex_unlock(&s.lock);
        }
        return 0;
    }
    case VIDIOC_QUERYBUF: {
        struct v4l2_buffer *buf = (struct v4l2_buffer *)arg;
        buf->length = s.width * s.height * 3U / 2U;
        return 0;
    }
    case VIDIOC_STREAMON: {
        assert(s.slots && s.queued == (1U << s.slots) - 1U);
        pthread_mutex_lock(&s.lock);
        ++s.streamon_calls;
        s.streamon_thread = pthread_self();
        const int err = s.streamon_errno;
        pthread_mutex_unlock(&s.lock);
        if (err != 0) {
            errno = err;
            return -1;
        }
        return 0;
    }
    case VIDIOC_STREAMOFF:
        s.queued = 0;
        pthread_mutex_lock(&s.lock);
        ++s.streamoff_calls;
        pthread_mutex_unlock(&s.lock);
        return 0;
    default:
        errno = EINVAL;
        return -1;
    }
}

static void test_capture(const xiaotai_camera_t *cam, const xiaotai_camera_mode_t *mode)
{
    void *self = cam->self;
    assert(cam->set_power(self, true) == XIAOTAI_OK);
    for (unsigned i = 0; i < 100; ++i) {
        assert(cam->open(self, mode) == XIAOTAI_OK);
        xiaotai_camera_frame_t frame = {0};
        s.poll_errno = i % 2 ? ETIMEDOUT : EAGAIN;
        s.dq_calls = s.ready_count = 0;
        assert(cam->borrow(self, &frame) == XIAOTAI_ERR_NOT_FOUND);
        assert(!frame.data && s.dq_calls == 1 && s.queued == 7U);
        s.dq_calls = 0;
        s.ready[0] = (completion_t){.index = 2};
        s.ready[1] = (completion_t){.index = 0, .flags = V4L2_BUF_FLAG_ERROR};
        s.ready[2] = (completion_t){.index = 1};
        s.ready_count = 3;
        assert(cam->borrow(self, &frame) == XIAOTAI_OK);
        assert(frame.data && frame.sequence == 3 && frame.skipped == 1 && s.queued == 5U);
        assert(cam->borrow(self, &frame) == XIAOTAI_ERR_INVALID_STATE);
        assert(cam->close(self) == XIAOTAI_ERR_INVALID_STATE);
        assert(cam->release(self, &frame) == XIAOTAI_OK && !frame.data && s.queued == 7U);
        assert(cam->close(self) == XIAOTAI_OK);
    }
    assert(cam->set_power(self, false) == XIAOTAI_OK);
}

static void test_capture_faults(const xiaotai_camera_t *cam, const xiaotai_camera_mode_t *mode)
{
    /* Only two slots granted. Index 2 is invalid even though we asked for three.
     * Every injected QBUF failure targets slot 1 (bad frame or old candidate). */
    static const struct {
        completion_t ready[2];
        unsigned count;
        int poll_errno, q_errno;
        xiaotai_err_t expected;
    } cases[] = {
        {.poll_errno = EIO, .expected = XIAOTAI_FAIL},
        {{{0, 0}}, 1, EIO, 0, XIAOTAI_FAIL},
        {{{2, 0}}, 1, 0, 0, XIAOTAI_ERR_INVALID_RESPONSE},
        {{{0, 0}, {2, 0}}, 2, 0, 0, XIAOTAI_ERR_INVALID_RESPONSE},
        {{{1, V4L2_BUF_FLAG_ERROR}}, 1, 0, EIO, XIAOTAI_FAIL},
        {{{0, 0}, {1, V4L2_BUF_FLAG_ERROR}}, 2, 0, ENOMEM, XIAOTAI_ERR_NO_MEM},
        {{{1, 0}, {0, 0}}, 2, 0, EBUSY, XIAOTAI_ERR_INVALID_STATE},
        {{{1, 0}, {0, 0}}, 2, 0, ETIMEDOUT, XIAOTAI_FAIL},
        {.poll_errno = ENODEV, .expected = XIAOTAI_FAIL},
    };
    void *self = cam->self;
    assert(cam->set_power(self, true) == XIAOTAI_OK);
    s.slot_limit = 2;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        assert(cam->open(self, mode) == XIAOTAI_OK);
        memcpy(s.ready, cases[i].ready, sizeof(cases[i].ready));
        s.ready_count = cases[i].count;
        s.poll_errno = cases[i].poll_errno;
        s.q_errno = cases[i].q_errno;
        s.dq_calls = s.q_calls = 0;
        xiaotai_camera_frame_t frame = {0};
        const xiaotai_err_t actual = cam->borrow(self, &frame);
        if (actual != cases[i].expected)
            fprintf(stderr, "case %zu: got %d not %d; queued=0x%x loan=%d\n", i, actual,
                    cases[i].expected, s.queued, frame.data != NULL);
        assert(actual == cases[i].expected);
        assert(!frame.data && cam->release(self, &frame) == XIAOTAI_ERR_INVALID_ARG);
        assert(cam->borrow(self, &frame) == XIAOTAI_ERR_INVALID_STATE);
        assert(s.dq_calls == s.ready_count + (s.poll_errno != 0));
        assert(s.q_calls == (unsigned)(s.q_errno != 0));
        if (s.q_errno) assert(s.q_index == 1U);
        const unsigned stops = s.streamoff_calls, resets = s.reqbufs_zero_calls;
        s.i2c_lock_err = XIAOTAI_ERR_TIMEOUT;
        assert(cam->close(self) == XIAOTAI_ERR_TIMEOUT);
        assert(cam->borrow(self, &frame) == XIAOTAI_ERR_INVALID_STATE);
        s.i2c_lock_err = XIAOTAI_OK;
        assert(cam->close(self) == XIAOTAI_OK);
        assert(s.streamoff_calls == stops + 1 && s.reqbufs_zero_calls == resets + 1);
        assert(!s.fd_open && !s.slots && !s.queued);
        s.q_errno = 0;
    }
    s.slot_limit = 0;
    assert(cam->open(self, mode) == XIAOTAI_OK);
    s.ready[0] = (completion_t){.index = 0};
    s.ready_count = 1;
    s.dq_calls = 0;
    s.poll_errno = EAGAIN;
    xiaotai_camera_frame_t frame = {0};
    assert(cam->borrow(self, &frame) == XIAOTAI_OK);
    s.q_errno = EIO;
    assert(cam->release(self, &frame) == XIAOTAI_FAIL && !frame.data);
    assert(cam->borrow(self, &frame) == XIAOTAI_ERR_INVALID_STATE);
    s.q_errno = 0;
    assert(cam->close(self) == XIAOTAI_OK);
    assert(cam->set_power(self, false) == XIAOTAI_OK);
}

static void release_remaining_bulk_pool(void)
{
    while (s.alloc_count > 0) {
        assert(s.allocs[0].kind == XIAOTAI_MEM_BULK);
        xiaotai_mem_free(s.allocs[0].ptr);
    }
}

int main(void)
{
    /* Shared capture mode of the Waveshare P4 3.5 and 4.3 inch boards. */
    s.width = 1280U;
    s.height = 960U;

    const xiaotai_camera_csi_config_t cfg = {
        .sccb = s_sccb,
        .sensor_address = 0x36,
        .sccb_hz = 100000U,
        .width = s.width,
        .height = s.height,
        .fps = 45U,
        .rotation = 3U,
        .buffers = 3U,
    };
    const xiaotai_camera_t *cam = NULL;
    assert(xiaotai_camera_csi_create(&cfg, &cam) == XIAOTAI_OK && cam != NULL);
    const xiaotai_camera_mode_t mode = {
        .width = cfg.width,
        .height = cfg.height,
        .fps = cfg.fps,
        .format = XIAOTAI_CAMERA_YUV420_PAIRED,
    };

#if defined(portNUM_PROCESSORS) && (portNUM_PROCESSORS <= 1)
    /* Single-core chip: hold_dma_clock() and VIDIOC_STREAMON must execute
     * synchronously on the caller thread without spawning a helper task. */
    s.current_core_affinity = 1;
    assert(cam->set_power(cam->self, true) == XIAOTAI_OK);
    assert(s.dma_new_calls == 1U && s.dma_live == 1);
    assert(pthread_equal(s.dma_new_thread, pthread_self()));
    assert(s.task_creates == 0U && s.signals_live == 0 && s.internal_live == 0);

    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);
    assert(s.streamon_calls == 1U);
    assert(pthread_equal(s.streamon_thread, pthread_self()));
    assert(s.task_creates == 0U && s.signals_live == 0 && s.internal_live == 0);

    assert(cam->close(cam->self) == XIAOTAI_OK);
    assert(cam->set_power(cam->self, false) == XIAOTAI_OK);
    assert(s.fd_open == 0 && s.i2c_lock_depth == 0);
#else
    /* 1) Core-1 caller: hold_dma_clock() error paths must not leak memory,
     * signals, or DMA handles. */
    s.current_core_affinity = 1;

    s.fail_next_internal_calloc = true;
    assert(cam->set_power(cam->self, true) == XIAOTAI_ERR_NO_MEM);
    assert(s.dma_new_calls == 0U && s.dma_live == 0 && s.signals_live == 0 && s.internal_live == 0);

    s.signal_init_err = XIAOTAI_FAIL;
    assert(cam->set_power(cam->self, true) == XIAOTAI_FAIL);
    assert(s.dma_new_calls == 0U && s.dma_live == 0 && s.signals_live == 0 && s.internal_live == 0);
    s.signal_init_err = XIAOTAI_OK;

    s.task_create_err = XIAOTAI_ERR_NO_MEM;
    assert(cam->set_power(cam->self, true) == XIAOTAI_ERR_NO_MEM);
    assert(s.task_creates == 1U && s.last_task_core == 0 && s.last_task_stack == XIAOTAI_MEM_INTERNAL);
    assert(s.dma_new_calls == 0U && s.dma_live == 0 && s.signals_live == 0 && s.internal_live == 0);
    s.task_create_err = XIAOTAI_OK;

    /* 2) Core-1 caller: dw_gdma_new_channel() must execute on a Core-0 worker
     * thread (not caller thread); failure leaves dma_guard NULL for retry. */
    s.dma_new_err = ESP_ERR_INVALID_STATE;
    assert(cam->set_power(cam->self, true) == XIAOTAI_FAIL);
    assert(s.dma_new_calls == 1U && s.dma_live == 0);
    assert(!pthread_equal(s.dma_new_thread, pthread_self()));
    assert(s.task_creates == 2U && s.last_task_core == 0 && s.last_task_stack == XIAOTAI_MEM_INTERNAL);
    assert(s.signals_live == 0 && s.internal_live == 0);

    /* 3) Pinned Core-0 caller: hold_dma_clock() runs synchronously on caller
     * thread without spawning a helper task. */
    s.current_core_affinity = 0;
    s.dma_new_err = ESP_FAIL;
    assert(cam->set_power(cam->self, true) == XIAOTAI_FAIL);
    assert(s.dma_new_calls == 2U && s.dma_live == 0);
    assert(pthread_equal(s.dma_new_thread, pthread_self()));
    assert(s.task_creates == 2U && s.signals_live == 0 && s.internal_live == 0);
    s.dma_new_err = ESP_OK;

    /* 4) Unpinned caller (XIAOTAI_CORE_ANY / tskNO_AFFINITY, like media_camera):
     * hold_dma_clock() must STILL dispatch to Core-0 worker thread so an
     * unpinned task cannot migrate to Core 1 before dw_gdma_new_channel(). */
    s.current_core_affinity = TSK_NO_AFFINITY;
    assert(cam->set_power(cam->self, true) == XIAOTAI_OK);
    assert(s.dma_new_calls == 3U && s.dma_live == 1 && s.video_init_calls == 1U);
    assert(!pthread_equal(s.dma_new_thread, pthread_self()));
    assert(s.task_creates == 3U && s.last_task_core == 0 && s.last_task_stack == XIAOTAI_MEM_INTERNAL);
    assert(s.signals_live == 0 && s.internal_live == 0);

    /* 5) Core-1 caller: VIDIOC_STREAMON failure rolls back via park() with zero
     * leaked fd/signals/internal RAM, then retry succeeds on Core-0 worker. */
    s.current_core_affinity = 1;
    external = false;
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_NOT_SUPPORTED);
    external = true;
    cache.features = 0;
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_NOT_SUPPORTED);
    cache.features = XIAOTAI_CACHE_BULK;
    cache.limit = 128;
    s.streamon_errno = EBUSY;
    assert(cam->open(cam->self, &mode) == XIAOTAI_ERR_INVALID_STATE);
    assert(s.streamon_calls == 1U && !pthread_equal(s.streamon_thread, pthread_self()));
    assert(s.task_creates == 4U && s.fd_open == 0 && s.closes == 1U && s.reqbufs_zero_calls == 1U);
    assert(s.signals_live == 0 && s.internal_live == 0 && s.i2c_lock_depth == 0);

    s.streamon_errno = 0;
    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);
    assert(s.streamon_calls == 2U && !pthread_equal(s.streamon_thread, pthread_self()));
    assert(s.task_creates == 5U && s.last_task_core == 0 && s.last_task_stack == XIAOTAI_MEM_INTERNAL);
    assert(s.signals_live == 0 && s.internal_live == 0 && s.i2c_lock_depth == 0);
    assert(cam->close(cam->self) == XIAOTAI_OK);
    assert(s.fd_open == 0 && s.closes == 2U);

    /* 6) Pinned Core-0 caller: VIDIOC_STREAMON runs synchronously with 0 new
     * helper tasks. */
    s.current_core_affinity = 0;
    assert(cam->open(cam->self, &mode) == XIAOTAI_OK);
    assert(s.streamon_calls == 3U && pthread_equal(s.streamon_thread, pthread_self()));
    assert(s.task_creates == 5U && s.signals_live == 0 && s.internal_live == 0 && s.i2c_lock_depth == 0);
    assert(cam->close(cam->self) == XIAOTAI_OK);
    assert(cam->set_power(cam->self, false) == XIAOTAI_OK);

    /* Repeat power-on reuses dma_guard and video_ready without leaking channels. */
    s.current_core_affinity = 1;
    assert(cam->set_power(cam->self, true) == XIAOTAI_OK);
    assert(s.dma_new_calls == 3U && s.dma_live == 1 && s.video_init_calls == 1U);
    assert(cam->set_power(cam->self, false) == XIAOTAI_OK);
#endif
    test_capture_faults(cam, &mode);
    test_capture(cam, &mode);
    release_remaining_bulk_pool();
    assert(s.internal_live == 0 && s.bulk_live == 0 && s.signals_live == 0);
#if defined(portNUM_PROCESSORS) && (portNUM_PROCESSORS <= 1)
    puts("hal_camera_csi_idf_unicore: ok");
#else
    puts("hal_camera_csi_idf: ok");
#endif
    return 0;
}
