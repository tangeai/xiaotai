// SPDX-License-Identifier: MIT
/* ESP32-P4 hardware PPA (Pixel Processing Accelerator) SRM & Fill backend
 * (driver/ppa.h) for RGB565 hardware scaling, rotation, and border fill.
 *
 * Hardware invariants:
 * - Persistent PPA SRM and Fill clients warmed up early before Wi-Fi/RTC/audio
 *   fragment internal DMA SRAM, serialized by a static internal-RAM mutex.
 * - Strict output buffer pointer & size cache-line alignment validation before
 *   invoking ESP-IDF's ppa_do_scale_rotate_mirror / ppa_do_fill so unsupported
 *   geometries or unaligned buffers fall back cleanly to software with zero
 *   error spam or cache corruption.
 * - Explicit M2C cache invalidation of the written output window after PPA
 *   completion guarantees CPU readers never observe stale speculative lines. */
#include "ppa_internal.h"

#include <limits.h>
#include <string.h>

#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_private/esp_cache_private.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "hal/dma2d_ll.h"
#include "hal/ppa_ll.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/mem.h"

#define PPA_TAG "ppa_idf"

enum {
    PPA_LOCK_MS = 80,
    PPA_WAIT_MS = 100,
    PPA_SLOW_MS = 40,
    PPA_LOCK_UNINIT = 0U,
    PPA_LOCK_INITING = 1U,
    PPA_LOCK_READY = 2U,
};

static atomic_uchar s_lock_state = PPA_LOCK_UNINIT;
static xiaotai_mutex_t s_ppa_lock;
static ppa_client_handle_t s_srm_client;
static ppa_client_handle_t s_fill_client;
static size_t s_int_align;
static size_t s_ext_align;
static bool s_int_align_ready;
static bool s_ext_align_ready;

/* A single loan for both clients. Only the mutex owner consumes done or
 * touches storage. The ISR never sees caller memory, even on a late IRQ. */
static xiaotai_signal_t s_done;
static bool s_pending;
static uint8_t *s_storage;
static uint8_t *s_detached; /* exclusive output retained until a late completion */
static size_t s_capacity;
static unsigned s_lock_ms;
static atomic_uint s_lock_timeouts, s_wait_timeouts, s_slow, s_failures;

typedef struct {
    int64_t in_bytes, in_copy, hw, m2c, out_copy;
    unsigned n, failed;
} srm_stages_t;

typedef struct {
    int64_t since;
    srm_stages_t strip, blit;
    unsigned direct;
} srm_stats_t;
static srm_stats_t s_stats;

static int64_t stage_us(int64_t begin, int64_t end)
{
    return end > begin ? end - begin : 0;
}

static void log_stages(const char *kind, const srm_stages_t *s)
{
    if (!s->n) return;
    XIAOTAI_LOGI(PPA_TAG, "srm %s in_bytes=%u in_copy_us=%u ppa_hw_us=%u m2c_us=%u out_copy_us=%u failed=%u",
                 kind, (unsigned)(s->in_bytes / s->n), (unsigned)(s->in_copy / s->n),
                 (unsigned)(s->hw / s->n), (unsigned)(s->m2c / s->n), (unsigned)(s->out_copy / s->n), s->failed);
}

static void record_srm(bool strip, size_t input, int64_t begin, int64_t submit, int64_t done,
                       int64_t synced, int64_t end, bool direct, xiaotai_err_t err)
{
    if ((!s_stats.strip.n && !s_stats.blit.n) || begin < s_stats.since)
        s_stats = (srm_stats_t){.since = begin};
    srm_stages_t *s = strip ? &s_stats.strip : &s_stats.blit;
    ++s->n;
    s_stats.direct += direct && err == XIAOTAI_OK;
    s->failed += err != XIAOTAI_OK;
    s->in_bytes += input;
    s->in_copy += stage_us(begin, submit);
    s->hw += stage_us(submit, done);
    s->m2c += stage_us(done, synced);
    s->out_copy += stage_us(synced, end);
    if (end - s_stats.since < 2000000) return;
    XIAOTAI_LOGI(PPA_TAG, "srm n=%u strip_n=%u direct=%u blit_n=%u failed=%u",
                 s_stats.strip.n + s_stats.blit.n, s_stats.strip.n, s_stats.direct,
                 s_stats.blit.n, s_stats.strip.failed + s_stats.blit.failed);
    log_stages("strip", &s_stats.strip);
    log_stages("blit", &s_stats.blit);
    s_stats = (srm_stats_t){0};
}

static unsigned elapsed_ms(int64_t start)
{
    return (unsigned)((xiaotai_time_us() - start) / 1000);
}

static void report(const char *stage, unsigned lock_ms, unsigned hw_ms, unsigned sw_ms, xiaotai_err_t err,
                   atomic_uint *counter)
{
    const unsigned count = atomic_fetch_add(counter, 1U) + 1U;
    if (count != 1U && count % 64U != 0U) return;
    XIAOTAI_LOGW(PPA_TAG, "stage=%s lock_ms=%u ppa_ms=%u sw_ms=%u err=%d lock_timeouts=%u timeouts=%u slow=%u failures=%u",
                 stage, lock_ms, hw_ms, sw_ms, (int)err, atomic_load(&s_lock_timeouts),
                 atomic_load(&s_wait_timeouts), atomic_load(&s_slow), atomic_load(&s_failures));
}

static xiaotai_err_t map_esp_err(esp_err_t err)
{
    switch (err) {
    case ESP_OK: return XIAOTAI_OK;
    case ESP_ERR_NO_MEM: return XIAOTAI_ERR_NO_MEM;
    case ESP_ERR_INVALID_ARG: return XIAOTAI_ERR_INVALID_ARG;
    case ESP_ERR_INVALID_STATE: return XIAOTAI_ERR_INVALID_STATE;
    case ESP_ERR_INVALID_SIZE: return XIAOTAI_ERR_INVALID_SIZE;
    case ESP_ERR_NOT_SUPPORTED: return XIAOTAI_ERR_NOT_SUPPORTED;
    case ESP_ERR_TIMEOUT: return XIAOTAI_ERR_TIMEOUT;
    default: return XIAOTAI_FAIL;
    }
}

static size_t align_up_sz(size_t v, size_t a)
{
    return (a > 1U) ? ((v + a - 1U) & ~(a - 1U)) : v;
}

static xiaotai_err_t ensure_lock(int64_t start)
{
    for (;;) {
        const unsigned char state = atomic_load_explicit(&s_lock_state, memory_order_acquire);
        if (state == PPA_LOCK_READY) return XIAOTAI_OK;
        if (state == PPA_LOCK_UNINIT) {
            unsigned char expected = PPA_LOCK_UNINIT;
            if (atomic_compare_exchange_strong_explicit(&s_lock_state, &expected, PPA_LOCK_INITING,
                                                        memory_order_acq_rel, memory_order_acquire)) {
                xiaotai_err_t err = xiaotai_mutex_init(&s_ppa_lock);
                if (err == XIAOTAI_OK) {
                    err = xiaotai_signal_init(&s_done);
                    if (err != XIAOTAI_OK) xiaotai_mutex_deinit(&s_ppa_lock);
                }
                if (err != XIAOTAI_OK) {
                    atomic_store_explicit(&s_lock_state, PPA_LOCK_UNINIT, memory_order_release);
                    return err;
                }
                atomic_store_explicit(&s_lock_state, PPA_LOCK_READY, memory_order_release);
                return XIAOTAI_OK;
            }
        }
        if (elapsed_ms(start) >= PPA_LOCK_MS) return XIAOTAI_ERR_TIMEOUT;
        xiaotai_delay_ms(1U);
    }
}

static bool on_done(ppa_client_handle_t client, ppa_event_data_t *event, void *data)
{
    (void)client;
    (void)event;
    (void)data;
    xiaotai_signal_give_from_isr(&s_done); /* port handles ISR yield */
    return false;
}

static esp_err_t register_client(const ppa_client_config_t *cfg, ppa_client_handle_t *client)
{
    const ppa_event_callbacks_t callbacks = {.on_trans_done = on_done};
    esp_err_t err = ppa_register_client(cfg, client);
    if (err != ESP_OK || !*client) return err;
    err = ppa_client_register_event_callbacks(*client, &callbacks);
    if (err != ESP_OK) {
        (void)ppa_unregister_client(*client);
        *client = NULL;
    }
    return err;
}

static xiaotai_err_t ensure_clients_locked(void)
{
    if (!s_int_align_ready) {
        size_t align = 0U;
        const esp_err_t err = esp_cache_get_alignment(MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA, &align);
        if (err != ESP_OK) {
            XIAOTAI_LOGE(PPA_TAG, "esp_cache_get_alignment(INTERNAL) failed: err=%d", (int)err);
            return map_esp_err(err);
        }
        if (align != 0U && (align & (align - 1U)) != 0U) {
            XIAOTAI_LOGE(PPA_TAG, "invalid internal cache alignment: %lu", (unsigned long)align);
            return XIAOTAI_FAIL;
        }
        s_int_align = align;
        s_int_align_ready = true;
    }
    if (!s_ext_align_ready) {
        size_t align = 0U;
        const esp_err_t err = esp_cache_get_alignment(MALLOC_CAP_SPIRAM | MALLOC_CAP_DMA, &align);
        if (err == ESP_OK) {
            if (align != 0U && (align & (align - 1U)) != 0U) {
                XIAOTAI_LOGE(PPA_TAG, "invalid external cache alignment: %lu", (unsigned long)align);
                return XIAOTAI_FAIL;
            }
            s_ext_align = align;
            s_ext_align_ready = true;
        } else if (err != ESP_ERR_NOT_SUPPORTED) {
            XIAOTAI_LOGE(PPA_TAG, "esp_cache_get_alignment(SPIRAM) failed: err=%d", (int)err);
            return map_esp_err(err);
        }
    }
    if (!s_srm_client) {
        const ppa_client_config_t srm_cfg = {
            .oper_type = PPA_OPERATION_SRM,
            .max_pending_trans_num = 1U,
            .data_burst_length = PPA_DATA_BURST_LENGTH_128,
            .flags = {.allow_pd = 0U},
        };
        const esp_err_t err = register_client(&srm_cfg, &s_srm_client);
        if (err != ESP_OK || !s_srm_client) {
            XIAOTAI_LOGE(PPA_TAG, "ppa_register_client(SRM) failed: err=%d", (int)err);
            s_srm_client = NULL;
            return err != ESP_OK ? map_esp_err(err) : XIAOTAI_FAIL;
        }
        XIAOTAI_LOGI(PPA_TAG, "hardware PPA SRM engine ready (int_align=%lu ext_align=%lu)",
                     (unsigned long)s_int_align, (unsigned long)s_ext_align);
    }
    if (!s_fill_client) {
        const ppa_client_config_t fill_cfg = {
            .oper_type = PPA_OPERATION_FILL,
            .max_pending_trans_num = 1U,
            .data_burst_length = PPA_DATA_BURST_LENGTH_128,
            .flags = {.allow_pd = 0U},
        };
        const esp_err_t err = register_client(&fill_cfg, &s_fill_client);
        if (err != ESP_OK || !s_fill_client) {
            XIAOTAI_LOGW(PPA_TAG, "ppa_register_client(FILL) failed: err=%d (using CPU fill)", (int)err);
            s_fill_client = NULL;
        }
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t acquire(void)
{
    const int64_t start = xiaotai_time_us();
    xiaotai_err_t err = ensure_lock(start);
    const unsigned spent = elapsed_ms(start);
    if (err == XIAOTAI_OK && (spent >= PPA_LOCK_MS ||
        !xiaotai_mutex_lock(&s_ppa_lock, PPA_LOCK_MS - spent))) err = XIAOTAI_ERR_TIMEOUT;
    if (err != XIAOTAI_OK) {
        if (err == XIAOTAI_ERR_TIMEOUT) report("lock", elapsed_ms(start), 0, 0, err, &s_lock_timeouts);
        return err;
    }

    /* IDF recycles a nonblocking descriptor BEFORE on_trans_done. Only
     * consuming that one signal, never descriptor availability or elapsed
     * time, permits another submit, resize or write to either DMA window. */
    if (s_pending && !xiaotai_signal_take(&s_done, 0)) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_BUSY;
    }
    s_pending = false;
    if (s_detached) {
        xiaotai_mem_free(s_detached);
        s_detached = NULL;
    }
    s_lock_ms = elapsed_ms(start);
    err = ensure_clients_locked();
    if (err != XIAOTAI_OK) xiaotai_mutex_unlock(&s_ppa_lock);
    return err;
}

static xiaotai_err_t finish_dma(esp_err_t submit)
{
    if (submit != ESP_OK) return map_esp_err(submit);
    s_pending = !xiaotai_signal_take(&s_done, PPA_WAIT_MS);
    return s_pending ? XIAOTAI_ERR_TIMEOUT : XIAOTAI_OK;
}

static void report_dma(const char *stage, int64_t start, int64_t submit, int64_t finish, xiaotai_err_t err)
{
    const int64_t hw_us = finish - submit;
    const int64_t total_us = xiaotai_time_us() - start;
    if (err == XIAOTAI_OK && total_us + (int64_t)s_lock_ms * 1000 < PPA_SLOW_MS * 1000) return;
    report(s_pending ? "wait" : err == XIAOTAI_OK ? "done" : stage,
           s_lock_ms, (unsigned)(hw_us / 1000), (unsigned)((total_us - hw_us) / 1000), err,
           s_pending ? &s_wait_timeouts : err == XIAOTAI_OK ? &s_slow : &s_failures);
}

static size_t dst_cache_alignment(const void *ptr)
{
    return esp_ptr_external_ram(ptr) ? s_ext_align : s_int_align;
}

static bool valid_dst_buffer(const void *dst, uint32_t capacity)
{
    if (!dst || capacity == 0U) return false;
    const bool is_ext = esp_ptr_external_ram(dst);
    if (!is_ext && !esp_ptr_internal(dst)) return false;
    if (is_ext ? !s_ext_align_ready : !s_int_align_ready) return false;
    const size_t align = is_ext ? s_ext_align : s_int_align;
    if (align > 0U && ((((uintptr_t)dst & (align - 1U)) != 0U) || ((capacity & (align - 1U)) != 0U))) {
        return false;
    }
    return true;
}

/* Keep input and output on separate cache lines. Only active source
 * pixels are copied, so a cropped, padded source needs no trailing bytes. */
static bool reserve_dma(size_t input, size_t output, uint8_t **dst, uint32_t *capacity)
{
    size_t align = s_ext_align > s_int_align ? s_ext_align : s_int_align;
    if (align < 128U) align = 128U;
    input = align_up_sz(input, align);
    output = align_up_sz(output, align);
    if (input + output > s_capacity) {
        xiaotai_mem_free(s_storage);
        s_storage = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, align, input + output);
        s_capacity = s_storage ? input + output : 0;
        if (!s_storage) return false;
    }
    *dst = s_storage + input;
    *capacity = (uint32_t)output;
    return true;
}

static void copy_rows(uint8_t *dst, size_t dst_stride, const uint8_t *src, size_t src_stride,
                      size_t bytes, uint16_t rows)
{
    if (bytes == dst_stride && bytes == src_stride) {
        memcpy(dst, src, bytes * rows);
        return;
    }
    for (size_t row = 0; row < rows; ++row)
        memcpy(dst + row * dst_stride, src + row * src_stride, bytes);
}

/* A plain canvas blit needs just one synchronous copy. Keep the packed
 * snapshot for overlapping spans, including overlap between different rows. */
static bool copy_plain_blit(const xt_ppa_srm_rgb565_t *op, const uint8_t *src, size_t bytes)
{
    if (!op->flush_dst_before || op->require_exact_dst || op->dst_owner || op->ccw_qturns || op->src_swap_bytes ||
        op->src_w != op->dst_w || op->src_h != op->dst_h) return false;
    const size_t stride = op->dst_pic_w * 2U;
    uint8_t *dst = op->dst + op->dst_y * stride + op->dst_x * 2U;
    const uintptr_t a = (uintptr_t)src, b = (uintptr_t)dst;
    const size_t rows = op->src_h - 1U;
    if (a <= b ? b - a < rows * op->src_stride_bytes + bytes : a - b < rows * stride + bytes)
        return false;
    copy_rows(dst, stride, src, op->src_stride_bytes, bytes, op->src_h);
    return true;
}

/* Staging contains just the filled rectangle. No caller borders or dirty
 * padding to preserve, even when its destination starts mid-cache-line. */
static xiaotai_err_t fill_rgb565_locked(uint8_t *dst, uint32_t capacity,
                                       uint16_t w, uint16_t h, uint16_t color_rgb565)
{
    if (s_fill_client) {
        const uint8_t r5 = (uint8_t)((color_rgb565 >> 11U) & 0x1FU);
        const uint8_t g6 = (uint8_t)((color_rgb565 >> 5U) & 0x3FU);
        const uint8_t b5 = (uint8_t)(color_rgb565 & 0x1FU);
        const ppa_fill_oper_config_t cfg = {
            .out = {
                .buffer = dst,
                .buffer_size = capacity,
                .pic_w = w,
                .pic_h = h,
                .fill_cm = PPA_FILL_COLOR_MODE_RGB565,
            },
            .fill_block_w = w,
            .fill_block_h = h,
            .fill_argb_color = {
                .a = 0xFFU,
                .r = (uint8_t)((r5 << 3U) | (r5 >> 2U)),
                .g = (uint8_t)((g6 << 2U) | (g6 >> 4U)),
                .b = (uint8_t)((b5 << 3U) | (b5 >> 2U)),
            },
            .mode = PPA_TRANS_MODE_NON_BLOCKING,
        };
        const int64_t start = xiaotai_time_us();
        const esp_err_t hw_err = ppa_do_fill(s_fill_client, &cfg);
        const xiaotai_err_t err = finish_dma(hw_err);
        report_dma("fill_submit", start, start, xiaotai_time_us(), err);
        if (hw_err == ESP_OK) {
            if (err != XIAOTAI_OK) return err; /* no CPU fallback into a live DMA */
            if (dst_cache_alignment(dst))
                return map_esp_err(esp_cache_msync(dst, capacity, ESP_CACHE_MSYNC_FLAG_DIR_M2C));
            return XIAOTAI_OK;
        }
    }

    /* No DMA accepted. The only consumer is the CPU publication below. */
    uint16_t *pixels = (uint16_t *)dst;
    for (size_t i = 0; i < (size_t)w * h; ++i) pixels[i] = color_rgb565;
    return XIAOTAI_OK;
}

static ppa_srm_rotation_angle_t map_ccw_angle(uint8_t ccw_qturns)
{
    switch (ccw_qturns & 3U) {
    case 1U: return PPA_SRM_ROTATION_ANGLE_90;
    case 2U: return PPA_SRM_ROTATION_ANGLE_180;
    case 3U: return PPA_SRM_ROTATION_ANGLE_270;
    default: return PPA_SRM_ROTATION_ANGLE_0;
    }
}

/* Compute exact PPA SRM quantized scale factor so quantized output dimensions
 * stay strictly within [1, target] and never overflow the destination window. */
static bool compute_srm_scale(uint32_t in_dim, uint32_t target_dim, float *scale_out, uint32_t *out_dim)
{
    if (in_dim == 0U || target_dim == 0U) return false;
    if (in_dim == target_dim) {
        *scale_out = 1.0f;
        *out_dim = in_dim;
        return true;
    }
    const uint32_t frag_max = PPA_LL_SRM_SCALING_FRAG_MAX;
    /* Start from floor(target_dim * frag_max / in_dim) so quantized size <= target_dim. */
    uint64_t q = ((uint64_t)target_dim * (uint64_t)frag_max) / (uint64_t)in_dim;
    if (q == 0ULL) return false;
    /* Only try q + 1 if q strictly undershoots target_dim (recovers rounding loss
     * without stretching small exact ratios such as 10 -> 20 into 2.0625x). */
    const uint64_t cur_out = ((q / frag_max) * in_dim) + (((q % frag_max) * in_dim) / frag_max);
    if (cur_out < target_dim) {
        const uint64_t next_q = q + 1ULL;
        const uint64_t next_out = ((next_q / frag_max) * in_dim) + (((next_q % frag_max) * in_dim) / frag_max);
        if (next_out <= target_dim) q = next_q;
    }

    while (q > 0ULL) {
        const uint32_t s_int = (uint32_t)(q / frag_max);
        const uint32_t s_frag = (uint32_t)(q % frag_max);
        if (s_int >= PPA_LL_SRM_SCALING_INT_MAX) return false;
        const uint32_t prod = s_int * in_dim + (s_frag * in_dim) / frag_max;
        if (prod > 0U && prod <= target_dim) {
            /* Add quarter-step bias (+0.25/frag_max) so float->int truncation in
             * ppa_srm.c: (uint32_t)(scale * frag_max) recovers q deterministically. */
            *scale_out = ((float)q + 0.25f) / (float)frag_max;
            *out_dim = prod;
            return true;
        }
        --q;
    }
    return false;
}

/* Publish only completed pixels. Clear quantization gaps in the same pass
 * rather than starting up to two additional DMA jobs and copying zeros. */
static void publish_srm(const xt_ppa_srm_rgb565_t *op, const uint8_t *pixels, uint16_t w, uint16_t h)
{
    const size_t stride = op->dst_pic_w * 2U;
    const size_t bytes = w * 2U;
    uint8_t *dst = op->dst + op->dst_y * stride + op->dst_x * 2U;
    if (op->clear_uncovered_dst && w < op->dst_w) {
        for (size_t y = 0; y < h; ++y) {
            memcpy(dst + y * stride, pixels + y * bytes, bytes);
            memset(dst + y * stride + bytes, 0, op->dst_w * 2U - bytes);
        }
    } else {
        copy_rows(dst, stride, pixels, bytes, bytes, h);
    }
    if (op->clear_uncovered_dst) {
        for (size_t y = h; y < op->dst_h; ++y)
            memset(dst + y * stride, 0, op->dst_w * 2U);
    }
}

xiaotai_err_t xt_ppa_prewarm(void)
{
    xiaotai_err_t err = acquire();
    if (err == XIAOTAI_OK) xiaotai_mutex_unlock(&s_ppa_lock);
    return err;
}

/* Use one fixed-point factor for both axes. The hardware truncates
 * each product independently, so centre the resulting integer picture. */
static bool fit_scale(const xt_ppa_srm_rgb565_t *op, uint32_t target_x, uint32_t target_y,
                      float *scale, uint32_t *w, uint32_t *h)
{
    if (!op->dst_owner || *op->dst_owner != op->dst || op->dst_x || op->dst_y ||
        op->dst_w != op->dst_pic_w || op->dst_h != op->dst_pic_h) return false;
    const uint32_t unit = PPA_LL_SRM_SCALING_FRAG_MAX;
    const uint32_t qx = target_x * unit / op->src_w, qy = target_y * unit / op->src_h;
    const uint32_t q = qx < qy ? qx : qy;
    if (!q || q >= PPA_LL_SRM_SCALING_INT_MAX * unit) return false;
    *scale = (float)q / unit;
    *w = op->src_w * q / unit;
    *h = op->src_h * q / unit;
    return *w && *h && *w <= target_x && *h <= target_y;
}

static xiaotai_err_t prepare_borders(const xt_ppa_srm_rgb565_t *op, ppa_srm_oper_config_t *cfg,
                                     uint32_t w, uint32_t h)
{
    const uint32_t dx = op->dst_pic_w - w, dy = op->dst_pic_h - h;
    if (!dx && !dy) return XIAOTAI_OK;
    const uint32_t left = (dx + op->fit->reverse_x) / 2, top = (dy + op->fit->reverse_y) / 2;
    cfg->out.pic_w = op->dst_pic_w;
    cfg->out.pic_h = op->dst_pic_h;
    cfg->out.block_offset_x = left;
    cfg->out.block_offset_y = top;
    uint16_t *row = (uint16_t *)op->dst;
    for (unsigned y = 0; y < op->dst_pic_h; ++y, row += op->dst_pic_w) {
        const bool inside = y >= top && y < top + h;
        const unsigned end = inside ? left : op->dst_pic_w;
        for (unsigned x = 0; x < end; ++x) row[x] = op->fit->background;
        if (inside)
            for (unsigned x = left + w; x < op->dst_pic_w; ++x) row[x] = op->fit->background;
    }
    /* IDF invalidates whole lines before SRM. Publish every CPU-written
     * border, including lines shared with the DMA window, before that. */
    return map_esp_err(esp_cache_msync(op->dst, cfg->out.buffer_size, ESP_CACHE_MSYNC_FLAG_DIR_C2M));
}

static xiaotai_err_t validate_srm(const xt_ppa_srm_rgb565_t *op)
{
    if (!op || !op->src || !op->dst) return XIAOTAI_ERR_INVALID_ARG;
    if (op->src_w == 0U || op->src_h == 0U || op->dst_w == 0U || op->dst_h == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (op->ccw_qturns > 3U) return XIAOTAI_ERR_INVALID_ARG;
    if ((op->src_stride_bytes & 1U) != 0U || op->src_pic_w == 0U || op->src_pic_h == 0U ||
        op->src_pic_w != op->src_stride_bytes / 2U) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (op->src_pic_w > DMA2D_LL_DESC_2D_FIELD_MAX || op->src_pic_h > DMA2D_LL_DESC_2D_FIELD_MAX ||
        op->dst_pic_w > DMA2D_LL_DESC_2D_FIELD_MAX || op->dst_pic_h > DMA2D_LL_DESC_2D_FIELD_MAX) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if ((uint32_t)op->src_x + op->src_w > op->src_pic_w ||
        (uint32_t)op->src_y + op->src_h > op->src_pic_h ||
        (uint32_t)op->dst_x + op->dst_w > op->dst_pic_w ||
        (uint32_t)op->dst_y + op->dst_h > op->dst_pic_h) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const uint64_t dst_pic_bytes = (uint64_t)op->dst_pic_w * (uint64_t)op->dst_pic_h * 2ULL;
    if (dst_pic_bytes == 0ULL || dst_pic_bytes > (uint64_t)op->dst_capacity) {
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xt_ppa_srm_rgb565(const xt_ppa_srm_rgb565_t *op)
{
    xiaotai_err_t err = validate_srm(op);
    if (err != XIAOTAI_OK) return err;
    const bool sideways = (op->ccw_qturns == 1U || op->ccw_qturns == 3U);
    const uint32_t target_for_x = sideways ? op->dst_h : op->dst_w;
    const uint32_t target_for_y = sideways ? op->dst_w : op->dst_h;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    uint32_t scaled_x = 0U;
    uint32_t scaled_y = 0U;
    if (op->fit) {
        if (!fit_scale(op, target_for_x, target_for_y, &scale_x, &scaled_x, &scaled_y))
            return XIAOTAI_ERR_NOT_SUPPORTED;
        scale_y = scale_x;
    } else if (!compute_srm_scale(op->src_w, target_for_x, &scale_x, &scaled_x) ||
               !compute_srm_scale(op->src_h, target_for_y, &scale_y, &scaled_y)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const uint32_t actual_out_w = sideways ? scaled_y : scaled_x;
    const uint32_t actual_out_h = sideways ? scaled_x : scaled_y;
    if (actual_out_w == 0U || actual_out_h == 0U ||
        op->dst_x + actual_out_w > op->dst_pic_w || op->dst_y + actual_out_h > op->dst_pic_h) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (op->require_exact_dst && (actual_out_w != op->dst_w || actual_out_h != op->dst_h)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    err = acquire();
    if (err != XIAOTAI_OK) return err;

    if (!valid_dst_buffer(op->dst, op->dst_capacity)) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    /* IDF cleans the packed input and invalidates output before DMA.
     * Only an explicitly detachable strip or fit owns its rounded tail.
     * Borrowed surfaces (even perfectly aligned ones) remain staged. */
    const int64_t stage_start = xiaotai_time_us();
    const size_t row_bytes = op->src_w * 2U;
    const size_t active = actual_out_w * actual_out_h * 2U;
    const size_t destination = op->fit ? (size_t)op->dst_pic_w * op->dst_pic_h * 2U : active;
    const size_t aligned = align_up_sz(destination, dst_cache_alignment(op->dst));
    if ((uintptr_t)op->dst > UINTPTR_MAX - aligned) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    uint8_t **owner = op->dst_owner;
    const uint8_t *src = op->src + op->src_y * op->src_stride_bytes + op->src_x * 2U;
    if (copy_plain_blit(op, src, row_bytes)) {
        if (op->actual_out_w) *op->actual_out_w = actual_out_w;
        if (op->actual_out_h) *op->actual_out_h = actual_out_h;
        record_srm(false, 0, stage_start, stage_start, stage_start, stage_start,
                   xiaotai_time_us(), false, XIAOTAI_OK);
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_OK;
    }
    const bool exact_strip = op->require_exact_dst && !op->flush_dst_before && !op->dst_x && !op->dst_y &&
                             actual_out_w == op->dst_pic_w && actual_out_h == op->dst_pic_h;
    const bool direct = owner && *owner == op->dst && (exact_strip || op->fit) &&
                        aligned <= op->dst_capacity && esp_ptr_external_ram(op->dst) &&
                        esp_ptr_external_ram(op->dst + aligned - 1U);
    if (op->fit && !direct) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    uint8_t *output;
    uint32_t capacity;
    const size_t input = row_bytes * op->src_h;
    if (!reserve_dma(input, direct ? 0 : active, &output, &capacity)) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_NO_MEM;
    }
    if (direct) {
        output = *owner;
        capacity = (uint32_t)aligned;
    }
    /* Even aligned inputs are borrowed and reusable on timeout. IDF cleans
     * pic_w * block_h pixels, so keep both the copy and pitch tightly packed. */
    const int64_t copy_start = op->fit ? xiaotai_time_us() : 0;
    copy_rows(s_storage, row_bytes, src, op->src_stride_bytes, row_bytes, op->src_h);
    if (op->fit) op->fit->in_copy_us = stage_us(copy_start, xiaotai_time_us());
    ppa_srm_oper_config_t cfg = {
        .in = {
            .buffer = s_storage,
            .pic_w = op->src_w,
            .pic_h = op->src_h,
            .block_w = op->src_w,
            .block_h = op->src_h,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = output,
            .buffer_size = capacity,
            .pic_w = actual_out_w,
            .pic_h = actual_out_h,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .rotation_angle = map_ccw_angle(op->ccw_qturns),
        .scale_x = scale_x,
        .scale_y = scale_y,
        .mirror_x = false,
        .mirror_y = false,
        .rgb_swap = false,
        .byte_swap = op->src_swap_bytes,
        .alpha_update_mode = PPA_ALPHA_NO_CHANGE,
        .mode = PPA_TRANS_MODE_NON_BLOCKING,
    };

    if (op->fit) {
        err = prepare_borders(op, &cfg, actual_out_w, actual_out_h);
        if (err != XIAOTAI_OK) {
            xiaotai_mutex_unlock(&s_ppa_lock);
            return err;
        }
    }
    const int64_t start = xiaotai_time_us();
    const esp_err_t submit = ppa_do_scale_rotate_mirror(s_srm_client, &cfg);
    err = finish_dma(submit);
    const int64_t finish = xiaotai_time_us();
    if (op->fit) {
        op->fit->hw_us = stage_us(start, finish);
        if (submit == ESP_ERR_INVALID_ARG || submit == ESP_ERR_INVALID_SIZE) err = XIAOTAI_ERR_NOT_SUPPORTED;
    }
    /* Discard speculative reads after completion, before any CPU copy. */
    if (err == XIAOTAI_OK && dst_cache_alignment(output))
        err = map_esp_err(esp_cache_msync(output, capacity, ESP_CACHE_MSYNC_FLAG_DIR_M2C));
    const int64_t synced = xiaotai_time_us();
    if (direct && s_pending) {
        s_detached = output;
        *owner = NULL;
    }
    if (err == XIAOTAI_OK) {
        if (!direct) publish_srm(op, output, actual_out_w, actual_out_h);
        if (op->actual_out_w) *op->actual_out_w = actual_out_w;
        if (op->actual_out_h) *op->actual_out_h = actual_out_h;
    }
    const int64_t end = xiaotai_time_us();
    report_dma(submit == ESP_OK ? "srm_sync" : "srm_submit", stage_start, start, finish, err);
    /* The renderer requires an exact strip even if no provider was found.
     * Counting by owner would hide precisely those misses. */
    if (!op->fit) record_srm(op->require_exact_dst, input, stage_start, start, finish, synced, end, direct, err);
    xiaotai_mutex_unlock(&s_ppa_lock);
    return err;
}

xiaotai_err_t xt_ppa_fill_rgb565(uint8_t *dst, uint32_t dst_capacity,
                                 uint16_t pic_w, uint16_t pic_h,
                                 uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                 uint16_t color_rgb565)
{
    if (!dst || pic_w == 0U || pic_h == 0U || w == 0U || h == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if ((uint32_t)x + w > pic_w || (uint32_t)y + h > pic_h) return XIAOTAI_ERR_INVALID_ARG;
    if (pic_w > DMA2D_LL_DESC_2D_FIELD_MAX || pic_h > DMA2D_LL_DESC_2D_FIELD_MAX) return XIAOTAI_ERR_NOT_SUPPORTED;
    const uint64_t pic_bytes = (uint64_t)pic_w * (uint64_t)pic_h * 2ULL;
    if (pic_bytes == 0ULL || pic_bytes > (uint64_t)dst_capacity) return XIAOTAI_ERR_INVALID_SIZE;

    xiaotai_err_t err = acquire();
    if (err != XIAOTAI_OK) return err;

    if (!valid_dst_buffer(dst, dst_capacity)) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    uint8_t *dma;
    uint32_t capacity;
    if (!reserve_dma(0, (size_t)w * h * 2U, &dma, &capacity)) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_NO_MEM;
    }
    err = fill_rgb565_locked(dma, capacity, w, h, color_rgb565);
    if (err == XIAOTAI_OK) {
        const size_t stride = pic_w * 2U;
        const size_t offset = y * stride + x * 2U;
        copy_rows(dst + offset, stride, dma, w * 2U, w * 2U, h);
    }
    xiaotai_mutex_unlock(&s_ppa_lock);
    return err;
}

#ifdef XIAOTAI_PPA_TEST
unsigned xt_ppa_test_lock_timeouts(void) { return atomic_load(&s_lock_timeouts); }

void xt_ppa_test_reset(void)
{
    if (atomic_load_explicit(&s_lock_state, memory_order_acquire) == PPA_LOCK_READY) {
        if (!xiaotai_mutex_lock(&s_ppa_lock, PPA_LOCK_MS)) return;
        if (s_pending && !xiaotai_signal_take(&s_done, 0)) {
            xiaotai_mutex_unlock(&s_ppa_lock);
            return;
        }
        s_pending = false;
        xiaotai_mem_free(s_detached);
        s_detached = NULL;
        s_stats = (srm_stats_t){0};
        xiaotai_mem_free(s_storage);
        s_storage = NULL;
        s_capacity = 0;
        xiaotai_signal_deinit(&s_done);
        s_srm_client = NULL;
        s_fill_client = NULL;
        s_int_align = 0U;
        s_ext_align = 0U;
        s_int_align_ready = s_ext_align_ready = false;
        xiaotai_mutex_unlock(&s_ppa_lock);
        xiaotai_mutex_deinit(&s_ppa_lock);
        atomic_store_explicit(&s_lock_state, PPA_LOCK_UNINIT, memory_order_release);
    }
}
#endif
