// SPDX-License-Identifier: MIT
/* Host regression tests for port/esp-idf/camera_csi.c:
 * verifies DW-GDMA clock guard (hold_dma_clock) and VIDIOC_STREAMON Core-0
 * affinity dispatch, single worker reuse with a persistent completion signal,
 * synchronous fast path on Core 0 / single-core targets, and leak-free error
 * rollback, plus capture queue ownership across faults and reopen.
 * Compiled twice: dual-core (default) and single-core
 * (-DportNUM_PROCESSORS=1). */
#ifdef CSI_PRIVATE_VIDEO_FLAGS
#error Native video flags leaked out of the CSI archive
#endif
#define CAMERA_CSI_TEST_NO_SYSCALL_REDIRECT 1
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "driver/i2c_master.h"
#include "cache_mock.h"
#include "esp_private/dw_gdma.h"
#include "esp_video_device.h"
#include "esp_video_init.h"
#include "esp_video_ioctl.h"
#include "bus_idf.h"
#include "i2c_internal.h"
#include "linux/videodev2.h"
#include "xiaotai/port/camera.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

static unsigned first_queue;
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

static int s_dma_token;

static struct {
    pthread_mutex_t lock;
    int current_core_affinity;
    unsigned core_id_queries;

    unsigned task_creates;
    atomic_uint task_exits;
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
    bool hold_stop, stopping;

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
    int poll_errno, q_errno, stop_errno, reset_errno, close_errno, fmt_errno;
    unsigned query_calls, bytes, length, image, fps, pitch, grant;
    bool wrong_pointer, fail_bulk, not_external;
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
    void *ptr = calloc(count, size);
    assert(ptr != NULL);
    record_alloc(ptr, kind);
    return ptr;
}

void *xiaotai_mem_aligned(xiaotai_mem_kind_t kind, size_t alignment, size_t size)
{
    if (s.fail_bulk) return NULL;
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

static pthread_cond_t changed = PTHREAD_COND_INITIALIZER;
static bool notified;

void xiaotai_task_notify(xiaotai_task_t *task)
{
    assert(task);
    pthread_mutex_lock(&s.lock);
    notified = true;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&s.lock);
}

bool xiaotai_task_wait_notify(uint32_t ms)
{
    assert(ms == UINT32_MAX);
    pthread_mutex_lock(&s.lock);
    while (!notified) pthread_cond_wait(&changed, &s.lock);
    notified = false;
    pthread_mutex_unlock(&s.lock);
    return true;
}

xiaotai_err_t xiaotai_signal_init(xiaotai_signal_t *signal)
{
    assert(signal != NULL);
    assert(!is_bulk_allocation(signal));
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
    test_signal_t *sig = (test_signal_t *)(void *)signal;
    assert(sig && sig->inited);
    pthread_mutex_lock(&sig->mu);
    if (timeout_ms == UINT32_MAX) {
        while (!sig->given) pthread_cond_wait(&sig->cv, &sig->mu);
    } else {
        struct timespec deadline;
        assert(timespec_get(&deadline, TIME_UTC) == TIME_UTC);
        deadline.tv_sec += timeout_ms / 1000;
        deadline.tv_nsec += (timeout_ms % 1000) * 1000000L;
        deadline.tv_sec += deadline.tv_nsec / 1000000000L;
        deadline.tv_nsec %= 1000000000L;
        while (!sig->given) {
            int err = pthread_cond_timedwait(&sig->cv, &sig->mu, &deadline);
            if (err == ETIMEDOUT) {
                pthread_mutex_unlock(&sig->mu);
                return false;
            }
            assert(!err);
        }
    }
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
    if (!s.task_create_err) ++s.task_creates;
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
    ++s.task_exits;
    pthread_exit(NULL);
}

/* ----------------------------------------------------- mock IDF & V4L2 */

static int64_t now;
int64_t xiaotai_time_us(void) { return now; }
void xiaotai_delay_ms(uint32_t ms) { now += ms * 1000; }
bool xiaotai_mem_is_external(const void *ptr) { return !s.not_external && is_bulk_allocation(ptr); }

int xiaotai_mutex_init(xiaotai_mutex_t *m) { (void)m; return 0; }
bool xiaotai_mutex_lock(xiaotai_mutex_t *m, uint32_t ms)
{
    (void)m;
    assert(ms == UINT32_MAX || ms == 20 || ms == 0);
    if (s.i2c_lock_err) return false;
    assert(s.i2c_lock_depth++ == 0);
    return true;
}

void xiaotai_mutex_unlock(xiaotai_mutex_t *m)
{
    (void)m;
    assert(s.i2c_lock_depth-- == 1);
}

static unsigned masters;
static int other_token;
static bool other_open;
esp_err_t i2c_new_master_bus(const i2c_master_bus_config_t *cfg, i2c_master_bus_handle_t *bus)
{
    if (cfg->i2c_port == 1) {
        assert(!other_open && s.i2c_lock_depth == 1);
        *bus = (void *)&other_token;
        other_open = true;
        return ESP_OK;
    }
    assert(cfg->i2c_port == 0 && s.i2c_lock_depth == 1 && !masters);
    *bus = (void *)&s_bus_token;
    ++masters;
    return ESP_OK;
}

esp_err_t i2c_del_master_bus(i2c_master_bus_handle_t bus)
{
    if ((void *)bus == &other_token) {
        assert(other_open && s.i2c_lock_depth == 1);
        other_open = false;
        return ESP_OK;
    }
    assert((void *)bus == &s_bus_token && s.i2c_lock_depth == 1 && masters == 1);
    --masters;
    return ESP_OK;
}

int gpio_get_level(int pin) { (void)pin; return 1; }
esp_err_t i2c_master_bus_reset(i2c_master_bus_handle_t bus) { (void)bus; abort(); }

esp_err_t i2c_master_bus_add_device(i2c_master_bus_handle_t bus, const i2c_device_config_t *cfg,
                                    i2c_master_dev_handle_t *dev)
{
    assert((void *)bus == &s_bus_token && cfg->device_address == 0x36 && cfg->scl_speed_hz == 100000);
    assert(s.i2c_lock_depth == 1);
    *dev = (void *)&s_bus_token;
    return ESP_OK;
}

esp_err_t i2c_master_bus_rm_device(i2c_master_dev_handle_t dev)
{
    assert((void *)dev == &s_bus_token && s.i2c_lock_depth == 1);
    return ESP_OK;
}

esp_err_t i2c_master_transmit_receive(i2c_master_dev_handle_t dev, const uint8_t *tx, size_t n,
                                      uint8_t *rx, size_t m, int ms)
{
    assert((void *)dev == &s_bus_token && s.i2c_lock_depth == 1 && ms == 20);
    assert(n == 2 && m == 1 && tx[0] == 0x30 && tx[1] == 0x0a);
    *rx = 0x56;
    return ESP_OK;
}

esp_err_t i2c_master_transmit(i2c_master_dev_handle_t d, const uint8_t *b, size_t n, int t)
{
    (void)d; (void)b; (void)n; (void)t;
    abort();
}

esp_err_t i2c_master_receive(i2c_master_dev_handle_t d, uint8_t *b, size_t n, int t)
{
    (void)d; (void)b; (void)n; (void)t;
    abort();
}

esp_err_t i2c_master_probe(i2c_master_bus_handle_t bus, uint16_t address, int ms)
{
    (void)bus; (void)address; (void)ms;
    abort();
}

int bus_registry_lock(void) { return 0; }
void bus_registry_unlock(void) {}
int bus_reserve_route(int a, int b, int c) { assert((a == 4 || a == 6) && b == a + 1 && c == -1); return 0; }
void bus_release_i2c_pins(uint32_t a, uint32_t b) { assert((a == 4 || a == 6) && b == a + 1); }
int bus_pin_setup(uint32_t p, uint32_t d, uint32_t v) { (void)p; (void)d; (void)v; abort(); }
int bus_pin_write(uint32_t p, uint32_t v) { (void)p; (void)v; abort(); }
int bus_pin_reset(uint32_t p) { (void)p; abort(); }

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

static void *competing_prepare(void *arg)
{
    (void)arg;
    const xiaotai_camera_csi_ops_t *camera = xiaotai_chip_query(XIAOTAI_CHIP_CAMERA)->ops;
    assert(other_open && camera->prepare_csi(0, 1, 0) == XIAOTAI_ERR_BUSY);
    return NULL;
}

esp_err_t esp_video_init(const esp_video_init_config_t *config)
{
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, competing_prepare, NULL));
    assert(!pthread_join(thread, NULL));
    assert(config && config->csi && config->csi->sccb_config.i2c_handle == (void *)&s_bus_token);
    assert(masters == 1 && !config->csi->sccb_config.init_sccb);
    pthread_mutex_lock(&s.lock);
    assert(config->csi->sccb_config.freq == 100000 && s.i2c_lock_depth == 1);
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
    if (s.close_errno) {
        pthread_mutex_unlock(&s.lock);
        errno = s.close_errno;
        return -1;
    }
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
    case VIDIOC_G_SENSOR_FMT: {
        esp_cam_sensor_format_t *fmt = arg;
        *fmt = (esp_cam_sensor_format_t){s.width, s.height, s.fps};
        return 0;
    }
    case VIDIOC_QUERYCAP:
        ++s.query_calls;
        if (s.fmt_errno) { errno = s.fmt_errno; return -1; }
        return 0;
    case VIDIOC_S_DQBUF_TIMEOUT:
    case VIDIOC_S_FMT:
        return 0;
    case VIDIOC_QBUF: {
        const struct v4l2_buffer *buf = arg;
        assert(buf->index < s.slots && !(s.queued & (1U << buf->index)));
        if (!(first_queue & (1U << buf->index))) {
            assert(cleaned == (void *)(uintptr_t)buf->m.userptr && cleaned_bytes == buf->length);
            first_queue |= 1U << buf->index;
        } else {
            assert(!cleaned); /* returned, erroneous and superseded slots remain clean */
        }
        cleaned = NULL;
        assert(buf->length % 64 == 0);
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
        buf->bytesused = s.bytes;
        if (s.wrong_pointer) buf->m.userptr = 1;
        if (buf->index < s.slots) s.queued &= ~(1U << buf->index);
        return 0;
    }
    case VIDIOC_G_FMT: {
        struct v4l2_format *fmt = (struct v4l2_format *)arg;
        fmt->fmt.pix.width = s.width;
        fmt->fmt.pix.height = s.height;
        fmt->fmt.pix.pixelformat = V4L2_PIX_FMT_YUV420;
        fmt->fmt.pix.field = V4L2_FIELD_NONE;
        fmt->fmt.pix.sizeimage = s.image;
        fmt->fmt.pix.bytesperline = s.pitch;
        return 0;
    }
    case VIDIOC_REQBUFS: {
        struct v4l2_requestbuffers *rb = (struct v4l2_requestbuffers *)arg;
        if (!rb->count && s.reset_errno) { errno = s.reset_errno; return -1; }
        if (!rb->count) s.queued = 0;
        if (rb->count && s.grant) rb->count = s.grant;
        if (s.slot_limit && rb->count > s.slot_limit) rb->count = s.slot_limit;
        first_queue = 0;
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
        buf->length = s.length;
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
        if (s.stop_errno) { errno = s.stop_errno; return -1; }
        s.queued = 0;
        pthread_mutex_lock(&s.lock);
        ++s.streamoff_calls;
        s.stopping = true;
        pthread_cond_broadcast(&changed);
        while (s.hold_stop) pthread_cond_wait(&changed, &s.lock);
        s.stopping = false;
        pthread_mutex_unlock(&s.lock);
        return 0;
    default:
        errno = EINVAL;
        return -1;
    }
}

static const xiaotai_camera_csi_ops_t *ops;
static const xiaotai_stream_ops_t *io;
static xiaotai_stream_t *stream;
static xiaotai_stream_config_t config = {sizeof(config), 0, XIAOTAI_CAMERA_CAPTURE,
                                         XIAOTAI_FORMAT_YUV420_PAIRED, 1280, 960, 0, 0};
static xiaotai_camera_csi_options_t options = {sizeof(options), 45, 3, 0, 0, 0};
static uint32_t alignment;
static xiaotai_buffer_t frame = {.struct_size = sizeof(frame)};
static xiaotai_loan_t *loan;
static const uint8_t *pixels;

static int configure(void) { return ops->open_csi(&config, &options, &stream, &alignment); }
static int stop(void) { return io->close(stream, UINT32_MAX); }
static int capture(void) { return io->acquire(stream, &loan, &pixels, &frame, 0); }
static int start(void)
{
    int err = configure();
    if (err) return err;
    err = ops->start_csi(stream);
    if (err) assert(!stop());
    return err;
}

static void timeout_during_streamoff(void)
{
    /* A timed close cannot free the pool or submit a second STREAMOFF.
     * Retry on Core 0 while the worker is still inside the driver. */
    s.hold_stop = true;
    assert(io->close(stream, 0) == XIAOTAI_ERR_TIMEOUT);
    pthread_mutex_lock(&s.lock);
    while (!s.stopping) pthread_cond_wait(&changed, &s.lock);
    pthread_mutex_unlock(&s.lock);
    s.current_core_affinity = 0;
    assert(io->close(stream, 1) == XIAOTAI_ERR_TIMEOUT);
    assert(configure() == XIAOTAI_ERR_BUSY && s.bulk_live == 3);
    pthread_mutex_lock(&s.lock);
    s.hold_stop = false;
    pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&s.lock);
}

static void test_capture_faults(void)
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

    s.slot_limit = 2;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        assert(start() == XIAOTAI_OK);
        memcpy(s.ready, cases[i].ready, sizeof(cases[i].ready));
        s.ready_count = cases[i].count;
        s.poll_errno = cases[i].poll_errno;
        s.q_errno = cases[i].q_errno;
        s.dq_calls = s.q_calls = 0;
        pixels = NULL;
        const xiaotai_err_t actual = capture();
        if (actual != cases[i].expected)
            fprintf(stderr, "case %zu: got %d not %d; queued=0x%x loan=%d\n", i, actual,
                    cases[i].expected, s.queued, pixels != NULL);
        assert(actual == cases[i].expected);
        assert(!pixels);
        assert(capture() == XIAOTAI_ERR_INVALID_STATE);
        assert(s.dq_calls == s.ready_count + (s.poll_errno != 0));
        assert(s.q_calls == (unsigned)(s.q_errno != 0));
        if (s.q_errno) assert(s.q_index == 1U);
        const unsigned stops = s.streamoff_calls, resets = s.reqbufs_zero_calls;
        s.i2c_lock_err = XIAOTAI_ERR_TIMEOUT;
        assert(stop() == XIAOTAI_ERR_TIMEOUT);
        assert(capture() == XIAOTAI_ERR_INVALID_STATE);
        s.i2c_lock_err = XIAOTAI_OK;
        assert(stop() == XIAOTAI_OK);
        assert(s.streamoff_calls == stops + 1 && s.reqbufs_zero_calls == resets + 1);
        assert(!s.fd_open && !s.slots && !s.queued);
        s.q_errno = 0;
    }
    s.slot_limit = 0;
    assert(start() == XIAOTAI_OK);
    s.ready[0] = (completion_t){.index = 0};
    s.ready_count = 1;
    s.dq_calls = 0;
    s.poll_errno = EAGAIN;
    assert(!capture());
    s.q_errno = EIO;
    unsigned before = s.q_calls;
    assert(!io->release(loan) && s.q_calls == before);
    assert(capture() == XIAOTAI_FAIL && s.q_calls == before + 1);
    assert(capture() == XIAOTAI_ERR_INVALID_STATE && s.q_calls == before + 1);
    s.q_errno = 0;
    assert(!stop());
}

static void test_queue(void);

int main(void)
{
    s.width = 1280;
    s.height = 960;
    s.fps = 45;
    s.length = s.width * s.height * 3U / 2U;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CAMERA);
    assert(cap && (cap->features & XIAOTAI_CAMERA_CSI_QUEUE));
    ops = cap->ops;
    io = &ops->base.stream;
    assert(ops->prepare_csi(0, 2, 0) == XIAOTAI_ERR_NOT_FOUND);
    assert(ops->prepare_csi(0, 1, 0) == XIAOTAI_ERR_INVALID_STATE);
    const xiaotai_chip_cap_t *i2c = xiaotai_chip_query(XIAOTAI_CHIP_I2C);
    assert(i2c && (i2c->features & XIAOTAI_I2C_SHARED));
    const xiaotai_i2c_shared_ops_t *shared = i2c->ops;
    static xiaotai_i2c_t *wire;
    const xiaotai_i2c_config_t cfg = {sizeof(cfg), 0, 4, 5, 100000, 1};
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(!shared->open_config(&cfg, &wire));
    xiaotai_i2c_t *other = NULL;
    const xiaotai_i2c_config_t second = {sizeof(second), 1, 6, 7, 100000, 1};
    assert(!shared->open_config(&second, &other));
    options.fps++;
    assert(configure() == XIAOTAI_ERR_INVALID_STATE && !s.opens);
    options.fps--;
#if defined(portNUM_PROCESSORS) && (portNUM_PROCESSORS <= 1)
    /* Single-core chip: hold_dma_clock() and VIDIOC_STREAMON must execute
     * synchronously on the caller thread without spawning a helper task. */
    s.current_core_affinity = 1;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_OK);
    assert(s.dma_new_calls == 1U && s.dma_live == 1);
    assert(pthread_equal(s.dma_new_thread, pthread_self()));
    assert(s.task_creates == 0U && s.signals_live == 0 && s.internal_live == 0);

    assert(start() == XIAOTAI_OK);
    assert(s.streamon_calls == 1U);
    assert(pthread_equal(s.streamon_thread, pthread_self()));
    assert(s.task_creates == 0U && s.signals_live == 0 && s.internal_live == 0);

    assert(stop() == XIAOTAI_OK);
    assert(s.fd_open == 0 && s.i2c_lock_depth == 0);
#else
    /* 1) Core-1 caller: hold_dma_clock() error paths must not leak memory,
     * signals, or DMA handles. */
    s.current_core_affinity = 1;

    s.signal_init_err = XIAOTAI_FAIL;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_FAIL);
    assert(s.dma_new_calls == 0U && s.dma_live == 0 && s.signals_live == 0 && s.internal_live == 0);
    s.signal_init_err = XIAOTAI_OK;

    s.task_create_err = XIAOTAI_ERR_NO_MEM;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_ERR_NO_MEM);
    assert(s.task_creates == 0U && s.last_task_core == 0 && s.last_task_stack == XIAOTAI_MEM_INTERNAL);
    assert(s.dma_new_calls == 0U && s.dma_live == 0 && s.signals_live == 0 && s.internal_live == 0);
    s.task_create_err = XIAOTAI_OK;

    /* 2) Core-1 caller: dw_gdma_new_channel() must execute on a Core-0 worker
     * thread (not caller thread); failure leaves dma_guard NULL for retry. */
    s.dma_new_err = ESP_ERR_INVALID_STATE;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_FAIL);
    assert(s.dma_new_calls == 1U && s.dma_live == 0);
    assert(!pthread_equal(s.dma_new_thread, pthread_self()));
    assert(s.task_creates == 1U && s.last_task_core == 0 && s.last_task_stack == XIAOTAI_MEM_INTERNAL);
    assert(s.signals_live == 1 && s.internal_live == 0);

    /* 3) Pinned Core-0 caller: hold_dma_clock() runs synchronously on caller
     * thread without spawning a helper task. */
    s.current_core_affinity = 0;
    s.dma_new_err = ESP_FAIL;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_FAIL);
    assert(s.dma_new_calls == 2U && s.dma_live == 0);
    assert(pthread_equal(s.dma_new_thread, pthread_self()));
    assert(s.task_creates == 1U && s.signals_live == 1 && s.internal_live == 0);
    s.dma_new_err = ESP_OK;

    /* 4) Unpinned caller (XIAOTAI_CORE_ANY / tskNO_AFFINITY, like media_camera):
     * hold_dma_clock() must STILL dispatch to Core-0 worker thread so an
     * unpinned task cannot migrate to Core 1 before dw_gdma_new_channel(). */
    s.dma_return_null = true;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_FAIL && !s.dma_live);
    s.dma_return_null = false;
    s.current_core_affinity = TSK_NO_AFFINITY;
    s.video_init_err = ESP_ERR_NO_MEM;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_ERR_NO_MEM && s.dma_live == 1);
    assert(configure() == XIAOTAI_ERR_INVALID_STATE);
    // Failed video initialization did not leave a borrow on the controller.
    assert(!shared->base.close(wire) && !masters);
    assert(!shared->open_config(&cfg, &wire));
    s.video_init_err = ESP_OK;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_OK);
    assert(s.dma_new_calls == 4U && s.dma_live == 1 && s.video_init_calls == 2U);
    assert(!pthread_equal(s.dma_new_thread, pthread_self()));
    assert(s.task_creates == 1U && s.last_task_core == 0 && s.last_task_stack == XIAOTAI_MEM_INTERNAL);
    assert(s.signals_live == 1 && s.internal_live == 0);

    /* 5) Core-1 caller: VIDIOC_STREAMON failure rolls back via close() with zero
     * leaked fd/signals/internal RAM, then retry succeeds on Core-0 worker. */
    s.current_core_affinity = 1;
    external = false;
    assert(start() == XIAOTAI_ERR_NOT_SUPPORTED);
    external = true;
    cache.features = 0;
    assert(start() == XIAOTAI_ERR_NOT_SUPPORTED);
    cache.features = XIAOTAI_CACHE_BULK;
    cache.limit = 128;
    s.streamon_errno = EBUSY;
    assert(start() == XIAOTAI_ERR_INVALID_STATE);
    assert(s.streamon_calls == 1U && !pthread_equal(s.streamon_thread, pthread_self()));
    assert(s.fd_open == 0 && s.reqbufs_zero_calls >= 1U);
    assert(s.signals_live == 1 && s.internal_live == 0 && s.i2c_lock_depth == 0);

    s.streamon_errno = 0;
    assert(start() == XIAOTAI_OK);
    assert(s.streamon_calls == 2U && !pthread_equal(s.streamon_thread, pthread_self()));
    assert(s.last_task_core == 0 && s.last_task_stack == XIAOTAI_MEM_INTERNAL);
    assert(s.signals_live == 1 && s.internal_live == 0 && s.i2c_lock_depth == 0);
    assert(stop() == XIAOTAI_OK);
    assert(s.fd_open == 0 && s.closes == s.opens);

    /* 6) Pinned Core-0 caller: VIDIOC_STREAMON runs synchronously with 0 new
     * helper tasks. */
    s.current_core_affinity = 0;
    assert(start() == XIAOTAI_OK);
    assert(s.streamon_calls == 3U && pthread_equal(s.streamon_thread, pthread_self()));
    assert(s.signals_live == 1 && s.internal_live == 0 && s.i2c_lock_depth == 0);
    assert(stop() == XIAOTAI_OK);

    assert(!strcmp(s.last_task_name, "csi_core0") && s.last_task_stack_bytes == 6144);
    for (unsigned i = 0; i < 50; ++i) {
        const unsigned stops = s.streamoff_calls;
        s.current_core_affinity = 1;
        assert(!configure() && !ops->start_csi(stream));
        assert(pthread_equal(s.streamon_thread, s.dma_new_thread));
        if (i % 2 == 0) timeout_during_streamoff();
        assert(!stop());
        assert(s.streamoff_calls == stops + 1 && s.opens == s.closes);
        assert(!s.fd_open && !s.slots && !s.queued && !s.bulk_live && !s.internal_live);
    }
    assert(s.task_creates == 1 && s.task_exits == 0);

    /* Repeat power-on reuses dma_guard and prepared binding without leaking channels. */
    s.current_core_affinity = 1;
    assert(ops->prepare_csi(0, 0, 0) == XIAOTAI_OK);
    assert(s.dma_new_calls == 4U && s.dma_live == 1 && s.video_init_calls == 2U);
#endif
    assert(!shared->base.close(other) && !other_open);
    assert(ops->prepare_csi(0, 2, 0) == XIAOTAI_ERR_NOT_FOUND);
    assert(ops->prepare_csi(0, 1, 0) == XIAOTAI_ERR_INVALID_STATE);
    assert(ops->prepare_csi(0, 0, 1234) == XIAOTAI_ERR_NOT_SUPPORTED);
    xiaotai_i2c_t *client = NULL;
    assert(!shared->base.open(0, 100000, &client) && masters == 1);
    const uint8_t tx[] = {0x30, 0x0a};
    uint8_t id = 0;
    assert(!shared->base.transfer(client, 0x36, tx, sizeof(tx), &id, 1, 20) && id == 0x56);
    assert(!shared->release_cached(client));
    assert(!shared->base.close(client));
    test_capture_faults();
    test_queue();
    assert(shared->base.close(wire) == XIAOTAI_ERR_BUSY && masters == 1);
    assert(s.internal_live == 0 && s.bulk_live == 0 && s.signals_live == 1 &&
           s.task_creates == 1 && s.task_exits == 0);
#if defined(portNUM_PROCESSORS) && (portNUM_PROCESSORS <= 1)
    puts("port_camera_csi_idf_unicore: ok");
#else
    puts("port_camera_csi_idf: ok");
#endif
    return 0;
}

static void test_queue(void)
{
    s.current_core_affinity = 0;
    s.poll_errno = 0;
    s.image = s.length + 1;
    cache.limit = 128;
    const unsigned bytes = s.length;
    for (unsigned i = 0; i < 100; ++i) {
        assert(!start() && alignment == 128);
        s.ready_count = s.dq_calls = 0;
        s.poll_errno = i % 2 ? EAGAIN : ETIMEDOUT;
        assert(io->acquire(stream, &loan, &pixels, &frame, 2) == XIAOTAI_ERR_TIMEOUT);
        assert(s.queued == 7 && s.dq_calls >= 2);
        s.dq_calls = 0;
        s.ready[0] = (completion_t){0, V4L2_BUF_FLAG_ERROR};
        s.ready_count = 1;
        invalidated = NULL;
        assert(capture() == XIAOTAI_ERR_TIMEOUT && !invalidated);
        s.dq_calls = 0;
        s.ready[0] = (completion_t){2, 0};
        s.ready[1] = (completion_t){0, V4L2_BUF_FLAG_ERROR};
        s.ready[2] = (completion_t){1, 0};
        s.ready_count = 3;
        assert(!capture() && s.queued == 5 && s.dq_calls == 4);
        assert(frame.bytes == bytes && frame.capacity == bytes + 128 && frame.stride == 1920);
        assert(invalidated == pixels && invalidated_bytes == frame.capacity && !((uintptr_t)pixels % 128));
        xiaotai_camera_csi_info_t info = {.struct_size = sizeof(info)};
        assert(!ops->csi_info(loan, &info) && info.skipped == 1 && info.sequence == 3);
        assert(!ops->csi_info(loan, &info) && info.errors == 2 && info.buffers == 3);
        invalidated = NULL;
        assert(!io->release(loan) && !invalidated && !cleaned);
        s.dq_calls = 0;
        s.ready[0] = (completion_t){1, 0};
        s.ready_count = 1;
        assert(!capture() && invalidated == pixels && !cleaned);
        assert(capture() == XIAOTAI_ERR_BUSY && stop() == XIAOTAI_ERR_BUSY);
        assert(!io->release(loan) && !stop() && !s.bulk_live);
    }
    s.poll_errno = 0;
    config.width += 2;
    assert(configure() == XIAOTAI_ERR_NOT_SUPPORTED);
    config.width -= 2;
    options.exposure_us = XIAOTAI_CAMERA_EXPOSURE_AUTO;
    assert(configure() == XIAOTAI_ERR_NOT_SUPPORTED);
    options.exposure_us = 0;
    s.fps = 30;
    s.close_errno = ENOMEM;
    assert(configure() == XIAOTAI_ERR_NO_MEM);
    unsigned probes = s.query_calls;
    options.buffers = 5;
    assert(configure() == XIAOTAI_ERR_INVALID_ARG);
    options.buffers = 3;
    assert(configure() == XIAOTAI_ERR_NO_MEM && s.query_calls == probes);
    s.close_errno = 0;
    assert(configure() == XIAOTAI_ERR_NOT_SUPPORTED && s.query_calls == probes + 1);
    s.fps = 45;
    s.pitch = 1921;
    assert(configure() == XIAOTAI_ERR_NOT_SUPPORTED);
    s.pitch = 0;
    s.grant = 4;
    assert(configure() == XIAOTAI_ERR_INVALID_SIZE);
    s.grant = 0;
    s.length = UINT32_MAX;
    assert(configure() == XIAOTAI_ERR_INVALID_SIZE);
    s.length = bytes;
    s.fail_bulk = true;
    assert(configure() == XIAOTAI_ERR_NO_MEM);
    s.fail_bulk = false;
    s.not_external = true;
    assert(configure() == XIAOTAI_ERR_NOT_SUPPORTED);
    s.not_external = false;
    s.fmt_errno = ENODEV;
    assert(configure() == XIAOTAI_ERR_INVALID_RESPONSE);
    s.fmt_errno = 0;
    clean_result = XIAOTAI_ERR_TIMEOUT;
    assert(!configure() && ops->start_csi(stream) == XIAOTAI_FAIL);
    assert(ops->start_csi(stream) == XIAOTAI_ERR_INVALID_STATE && !stop());
    clean_result = 0;
    for (unsigned i = 0; i < 4; ++i) {
        assert(!start());
        s.dq_calls = 0;
        s.ready_count = i == 0 ? 2 : 1;
        s.ready[0] = s.ready[1] = (completion_t){0, 0};
        s.bytes = i == 1 ? bytes - 1 : 0;
        s.wrong_pointer = i == 2;
        invalidate_result = i == 3 ? XIAOTAI_ERR_NO_MEM : 0;
        assert(capture() == (i == 3 ? XIAOTAI_FAIL : XIAOTAI_ERR_INVALID_RESPONSE));
        assert(capture() == XIAOTAI_ERR_INVALID_STATE);
        assert(!stop());
    }
    invalidate_result = 0;
    assert(!start());
    timeout_during_streamoff();
    assert(!stop() && !s.bulk_live);
    assert(!start());
    s.stop_errno = EIO;
    assert(stop() == XIAOTAI_FAIL && s.bulk_live == 3);
    s.stop_errno = 0;
    s.reset_errno = EIO;
    assert(stop() == XIAOTAI_FAIL && s.bulk_live == 3);
    unsigned stops = s.streamoff_calls;
    s.reset_errno = 0;
    s.close_errno = EIO;
    assert(stop() == XIAOTAI_FAIL && s.bulk_live == 3);
    s.close_errno = 0;
    assert(!stop() && s.streamoff_calls == stops && !s.bulk_live && !s.fd_open);
}

// Other discovery entries do not participate in these isolated device tests.
const xiaotai_spi_ops_t bus_spi = {0};
const xiaotai_gpio_ops_t bus_gpio = {0};
const xiaotai_pwm_config_ops_t bus_pwm = {0};
const xiaotai_kv_ro_ops_t bus_kv_ro = {0};
