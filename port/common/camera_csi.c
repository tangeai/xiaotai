// SPDX-License-Identifier: MIT
/* Camera 1.4. Only the device half knows the native queue and interrupts. */
#include "csi_internal.h"
#include <stdatomic.h>
#include "bus_internal.h"
#include "xiaotai/port/mem.h"
#ifdef BUS_CAMERA_CSI
#include "streams_idf.h"
#endif

const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

enum phase { IDLE, ROLLBACK, CONFIGURED, RUNNING, STOPPING };
static struct {
    bool prepared;
    uint32_t port, hz;
    enum phase phase;
    xiaotai_stream_config_t config;
    xiaotai_camera_csi_options_t options;
    const xiaotai_cache_ops_t *cache;
    uint8_t *pool[CSI_SLOTS];
    uint32_t count, capacity, bytes, stride, errors;
    uint32_t queued, slot;
    bool returned;
    xiaotai_loan_t *loan;
    xiaotai_camera_csi_info_t info;
} q;

#define STREAM ((xiaotai_stream_t *)&q)

bool csi_bound(void) { return q.prepared; }

static int prepare_device(uint32_t endpoint, uint32_t port, uint32_t hz)
{
    if (endpoint) return XIAOTAI_ERR_NOT_FOUND;
    if (!hz) hz = 100000;
    if (q.prepared && port == q.port && hz == q.hz)
        return q.phase == IDLE ? XIAOTAI_OK : XIAOTAI_ERR_BUSY;
    bool busy = q.phase != IDLE;
#ifdef BUS_CAMERA_CSI
    busy = busy || csi_base_routed();
#endif
    int err = csi_device_prepare(port, hz, !busy && !q.prepared);
    if (err) return err;
    if (busy || q.prepared) return XIAOTAI_ERR_BUSY;
    q.port = port;
    q.hz = hz;
    q.prepared = true;
    return XIAOTAI_OK;
}

// One CSI endpoint can be requested on different controllers. The per-bus
// locks alone cannot protect the initial binding across those controllers.
static int prepare(uint32_t endpoint, uint32_t port, uint32_t hz)
{
    static atomic_flag preparing = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&preparing)) return XIAOTAI_ERR_BUSY;
    int err = prepare_device(endpoint, port, hz);
    atomic_flag_clear(&preparing);
    return err;
}

static int drain(uint32_t ms)
{
    int err = csi_device_close(ms);
    if (err) return err;
    for (unsigned i = 0; i < CSI_SLOTS; ++i) {
        if (q.pool[i]) xiaotai_mem_free(q.pool[i]);
        q.pool[i] = NULL;
    }
    q.phase = IDLE;
    q.errors = q.queued = 0;
    q.returned = false;
    return XIAOTAI_OK;
}

static int allocate_pool(csi_pool_t pool, uint32_t *alignment)
{
    if (!pool.count || pool.count > q.options.buffers) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CACHE);
    if (!cap || cap->struct_size < sizeof(*cap) || cap->id != XIAOTAI_CHIP_CACHE ||
        cap->major != XIAOTAI_CACHE_API_VERSION_MAJOR || !(cap->features & XIAOTAI_CACHE_BULK) ||
        !cap->limit || (cap->limit & (cap->limit - 1U)) || !cap->ops ||
        cap->ops_size < sizeof(*q.cache)) return XIAOTAI_ERR_NOT_SUPPORTED;
    q.cache = cap->ops;
    if (!q.cache->clean || !q.cache->invalidate) return XIAOTAI_ERR_NOT_SUPPORTED;
    uint32_t line = cap->limit < 64 ? 64 : cap->limit;
    uint32_t need = pool.minimum > q.bytes ? pool.minimum : q.bytes;
    if (need > UINT32_MAX - (line - 1U)) return XIAOTAI_ERR_INVALID_SIZE;
    q.capacity = (need + line - 1U) & ~(line - 1U);
    if (q.capacity > CSI_LIMIT) return XIAOTAI_ERR_INVALID_SIZE;
    q.count = pool.count;
    for (uint32_t i = 0; i < q.count; ++i) {
        q.pool[i] = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, line, q.capacity);
        if (!q.pool[i]) return XIAOTAI_ERR_NO_MEM;
        if ((uintptr_t)q.pool[i] % line || !csi_device_memory(q.pool[i]))
            return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    *alignment = line;
    return XIAOTAI_OK;
}

static int open_csi(const xiaotai_stream_config_t *c, const xiaotai_camera_csi_options_t *a,
                    xiaotai_stream_t **out, uint32_t *alignment)
{
    if (!c || !a || !out || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c) || a->struct_size < sizeof(*a)) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->mode != XIAOTAI_CAMERA_CAPTURE || c->channels || c->rate_hz || !c->width || !c->height ||
        ((c->width | c->height) & 1U) || !a->fps || a->fps > 1000000U || a->buffers > CSI_SLOTS ||
        (a->exposure_us != XIAOTAI_CAMERA_EXPOSURE_AUTO && a->exposure_us > 1000000U / a->fps) ||
        a->flip > XIAOTAI_CAMERA_ON || a->mirror > XIAOTAI_CAMERA_ON) return XIAOTAI_ERR_INVALID_ARG;
    if (c->width / 2U > CSI_LIMIT / 3U) return XIAOTAI_ERR_INVALID_SIZE;
    uint32_t stride = c->width / 2U * 3U;
    if (c->height > CSI_LIMIT / stride) return XIAOTAI_ERR_INVALID_SIZE;
    if (c->endpoint) return XIAOTAI_ERR_NOT_FOUND;
    if (c->format != XIAOTAI_FORMAT_YUV420_PAIRED) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (!q.prepared) return XIAOTAI_ERR_INVALID_STATE;
    if (q.phase == ROLLBACK) {
        int err = drain(UINT32_MAX);
        if (err) return err;
    }
    if (q.phase != IDLE) return XIAOTAI_ERR_BUSY;
    q.config = *c;
    q.options = *a;
    if (!q.options.buffers) q.options.buffers = 3;
    q.stride = stride;
    q.bytes = stride * c->height;
    q.phase = ROLLBACK;
    csi_pool_t pool = {0};
    int err = csi_device_open(&q.config, &q.options, &pool);
    if (!err) err = allocate_pool(pool, alignment);
    if (err) {
        int cleanup = drain(UINT32_MAX);
        return cleanup ? cleanup : err;
    }
    q.phase = CONFIGURED;
    *out = STREAM;
    return XIAOTAI_OK;
}

static int fault(int err)
{
    q.phase = STOPPING;
    return err;
}

static int enqueue(uint32_t i)
{
    int err = csi_device_queue(i, q.pool[i], q.capacity);
    if (err) return fault(err);
    q.queued |= 1U << i;
    return XIAOTAI_OK;
}

static int start(xiaotai_stream_t *s)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
    if (s != STREAM || q.phase != CONFIGURED) return XIAOTAI_ERR_INVALID_STATE;
    for (uint32_t i = 0; i < q.count; ++i) {
        /* Retire dirty lines from the previous allocation once, before
         * handing the whole slot to DMA. Only const loans leave this pool.
         * Dropping or returning a frame cannot dirty the CPU cache. */
        if (q.cache->clean(q.pool[i], q.capacity)) return fault(XIAOTAI_FAIL);
        int err = enqueue(i);
        if (err) return err;
    }
    int err = csi_device_start();
    if (err) return fault(err);
    q.phase = RUNNING;
    return XIAOTAI_OK;
}

static int latest(csi_completion_t *best, uint32_t *skipped)
{
    bool have = false;
    for (uint32_t n = 0; n <= q.count; ++n) {
        csi_completion_t frame = {0};
        int err = csi_device_poll(&frame);
        if (err == XIAOTAI_ERR_TIMEOUT) break;
        if (err) return fault(err);
        uint32_t i = frame.index;
        if (i >= q.count || !(q.queued & (1U << i)) ||
            (frame.address && frame.address != (uintptr_t)q.pool[i]) ||
            (frame.bytes && frame.bytes != q.bytes)) return fault(XIAOTAI_ERR_INVALID_RESPONSE);
        q.queued &= ~(1U << i);
        if (frame.bad) {
            if (q.errors != UINT32_MAX) ++q.errors;
            err = enqueue(i);
            if (err) return err;
            continue;
        }
        if (have) {
            err = enqueue(best->index);
            if (err) return err;
            ++*skipped;
        }
        *best = frame;
        have = true;
    }
    return have ? XIAOTAI_OK : XIAOTAI_ERR_TIMEOUT;
}

static int acquire(xiaotai_stream_t *s, xiaotai_loan_t **loan, const uint8_t **data,
                   xiaotai_buffer_t *b, uint32_t ms)
{
    if (!s || !loan || !data || !b) return XIAOTAI_ERR_INVALID_ARG;
    if (b->struct_size < sizeof(*b)) return XIAOTAI_ERR_INVALID_SIZE;
#ifdef BUS_CAMERA_CSI
    if (s != STREAM) return bus_camera.acquire(s, loan, data, b, ms);
#endif
    if (s != STREAM || q.phase != RUNNING) return XIAOTAI_ERR_INVALID_STATE;
    if (q.loan) return XIAOTAI_ERR_BUSY;
    bus_budget budget = budget_start(ms);
    if (q.returned) {
        int err = enqueue(q.slot);
        if (err) return err;
        q.returned = false;
    }
    csi_completion_t best = {0};
    uint32_t skipped = 0;
    for (;;) {
        int err = latest(&best, &skipped);
        if (!err) break;
        if (err != XIAOTAI_ERR_TIMEOUT || !remaining(budget)) return err;
        xiaotai_delay_ms(1);
        if (expired(budget)) return XIAOTAI_ERR_TIMEOUT;
    }
    q.slot = best.index;
    if (q.cache->invalidate(q.pool[q.slot], q.capacity)) return fault(XIAOTAI_FAIL);
    /* Opaque generation, never dereferenced. A delayed release must not
     * consume a newer loan of the very same slot. */
    static uintptr_t generation;
    generation += 2U;
    q.loan = (xiaotai_loan_t *)(generation | 1U);
    q.info = (xiaotai_camera_csi_info_t){sizeof(q.info), best.sequence, skipped, q.errors, q.count};
    q.errors = 0;
    *b = (xiaotai_buffer_t){b->struct_size, q.capacity, best.timestamp, q.bytes, q.stride,
                            0, 0, q.config.width, q.config.height};
    *loan = q.loan;
    *data = q.pool[q.slot];
    return XIAOTAI_OK;
}

static int info(xiaotai_loan_t *loan, xiaotai_camera_csi_info_t *out)
{
    if (!loan || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (out->struct_size < sizeof(*out)) return XIAOTAI_ERR_INVALID_SIZE;
    if (loan != q.loan) return XIAOTAI_ERR_INVALID_STATE;
    uint32_t size = out->struct_size;
    *out = q.info;
    out->struct_size = size;
    return XIAOTAI_OK;
}

static int release(xiaotai_loan_t *loan)
{
    if (!loan) return XIAOTAI_ERR_INVALID_ARG;
#ifdef BUS_CAMERA_CSI
    if (csi_base_routed()) return bus_camera.release(loan);
#endif
    if (loan != q.loan) return XIAOTAI_ERR_INVALID_STATE;
    /* QBUF can fail after acceptance. Only the next acquire may submit it. */
    q.returned = true;
    q.loan = NULL;
    return XIAOTAI_OK;
}

static int stop(xiaotai_stream_t *s, uint32_t ms)
{
    if (!s) return XIAOTAI_ERR_INVALID_ARG;
#ifdef BUS_CAMERA_CSI
    if (s != STREAM) return bus_camera.close(s, ms);
#endif
    if (s != STREAM || q.phase == IDLE || q.phase == ROLLBACK) return XIAOTAI_ERR_INVALID_STATE;
    q.phase = STOPPING;
    return q.loan ? XIAOTAI_ERR_BUSY : drain(ms);
}

static int base_open(const xiaotai_stream_config_t *c, xiaotai_stream_t **s, uint32_t *alignment)
{
#ifdef BUS_CAMERA_CSI
    return bus_camera.open(c, s, alignment);
#else
    if (!c || !s || !alignment) return XIAOTAI_ERR_INVALID_ARG;
    if (c->struct_size < sizeof(*c)) return XIAOTAI_ERR_INVALID_SIZE;
    return XIAOTAI_ERR_NOT_FOUND;
#endif
}

const xiaotai_camera_csi_ops_t bus_camera_csi = {
    .base.stream = {.open = base_open, .acquire = acquire, .release = release, .close = stop},
    .prepare_csi = prepare, .open_csi = open_csi, .start_csi = start, .csi_info = info};
