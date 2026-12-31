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

#define PPA_TAG "ppa_idf"

enum {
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

static uintptr_t align_down_up(uintptr_t v, size_t a)
{
    return (a > 1U) ? (v & ~(uintptr_t)(a - 1U)) : v;
}

static xiaotai_err_t ensure_lock(void)
{
    for (;;) {
        const unsigned char state = atomic_load_explicit(&s_lock_state, memory_order_acquire);
        if (state == PPA_LOCK_READY) return XIAOTAI_OK;
        if (state == PPA_LOCK_UNINIT) {
            unsigned char expected = PPA_LOCK_UNINIT;
            if (atomic_compare_exchange_strong_explicit(&s_lock_state, &expected, PPA_LOCK_INITING,
                                                        memory_order_acq_rel, memory_order_acquire)) {
                const xiaotai_err_t err = xiaotai_mutex_init(&s_ppa_lock);
                if (err != XIAOTAI_OK) {
                    atomic_store_explicit(&s_lock_state, PPA_LOCK_UNINIT, memory_order_release);
                    return err;
                }
                atomic_store_explicit(&s_lock_state, PPA_LOCK_READY, memory_order_release);
                return XIAOTAI_OK;
            }
        }
        xiaotai_delay_ms(1U);
    }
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
        const esp_err_t err = ppa_register_client(&srm_cfg, &s_srm_client);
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
        const esp_err_t err = ppa_register_client(&fill_cfg, &s_fill_client);
        if (err != ESP_OK || !s_fill_client) {
            XIAOTAI_LOGW(PPA_TAG, "ppa_register_client(FILL) failed: err=%d (using CPU fill)", (int)err);
            s_fill_client = NULL;
        }
    }
    return XIAOTAI_OK;
}

static bool valid_dst_buffer(const void *dst, uint32_t capacity, size_t *align_out)
{
    if (!dst || capacity == 0U) return false;
    const bool is_ext = esp_ptr_external_ram(dst);
    if (!is_ext && !esp_ptr_internal(dst)) return false;
    if (is_ext ? !s_ext_align_ready : !s_int_align_ready) return false;
    const size_t align = is_ext ? s_ext_align : s_int_align;
    if (align > 0U && ((((uintptr_t)dst & (align - 1U)) != 0U) || ((capacity & (align - 1U)) != 0U))) {
        return false;
    }
    if (align_out) *align_out = align;
    return true;
}

static bool window_needs_c2m_pre_flush(uint16_t pic_w, uint16_t x, uint16_t y,
                                       uint16_t w, uint16_t h, size_t align)
{
    if (align == 0U || w == 0U || h == 0U || pic_w == 0U) return false;
    if (x > 0U || w < pic_w) return true;
    if (align <= 1U) return false;
    const uint64_t off = (uint64_t)y * (uint64_t)pic_w * 2ULL;
    const uint64_t len = (uint64_t)h * (uint64_t)pic_w * 2ULL;
    return ((off & (align - 1U)) != 0ULL) || (((off + len) & (align - 1U)) != 0ULL);
}

static void sync_window_cache(uint8_t *dst, uint32_t dst_capacity, uint32_t pic_w,
                              uint32_t block_y, uint32_t block_h, size_t align, int flags)
{
    if (align == 0U || block_h == 0U || pic_w == 0U) return;
    const uint64_t off = (uint64_t)block_y * (uint64_t)pic_w * 2ULL;
    const uint64_t len = (uint64_t)block_h * (uint64_t)pic_w * 2ULL;
    if (off + len > (uint64_t)dst_capacity) return;
    const uintptr_t start = (uintptr_t)dst + (uintptr_t)off;
    const uintptr_t aligned_start = align_down_up(start, align);
    size_t aligned_len = align_up_sz((size_t)(len + (start - aligned_start)), align);
    const uintptr_t end_limit = (uintptr_t)dst + (uintptr_t)dst_capacity;
    if (aligned_start + aligned_len > end_limit) {
        aligned_len = (size_t)(end_limit - aligned_start);
    }
    if (aligned_len > 0U && (aligned_len & (align - 1U)) == 0U) {
        (void)esp_cache_msync((void *)aligned_start, aligned_len, flags);
    }
}

static void invalidate_window_m2c(uint8_t *dst, uint32_t dst_capacity, uint32_t pic_w,
                                  uint32_t block_y, uint32_t block_h, size_t align)
{
    sync_window_cache(dst, dst_capacity, pic_w, block_y, block_h, align, ESP_CACHE_MSYNC_FLAG_DIR_M2C);
}

static void flush_window_c2m(uint8_t *dst, uint32_t dst_capacity, uint32_t pic_w,
                             uint32_t block_y, uint32_t block_h, size_t align)
{
    sync_window_cache(dst, dst_capacity, pic_w, block_y, block_h, align, ESP_CACHE_MSYNC_FLAG_DIR_C2M);
}

static xiaotai_err_t fill_rgb565_locked(uint8_t *dst, uint32_t dst_capacity,
                                        uint16_t pic_w, uint16_t pic_h,
                                        uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                        uint16_t color_rgb565, size_t dst_align, bool pre_flushed)
{
    if (s_fill_client) {
        if (!pre_flushed && window_needs_c2m_pre_flush(pic_w, x, y, w, h, dst_align)) {
            flush_window_c2m(dst, dst_capacity, pic_w, y, h, dst_align);
        }
        const uint8_t r5 = (uint8_t)((color_rgb565 >> 11U) & 0x1FU);
        const uint8_t g6 = (uint8_t)((color_rgb565 >> 5U) & 0x3FU);
        const uint8_t b5 = (uint8_t)(color_rgb565 & 0x1FU);
        const ppa_fill_oper_config_t cfg = {
            .out = {
                .buffer = dst,
                .buffer_size = dst_capacity,
                .pic_w = pic_w,
                .pic_h = pic_h,
                .block_offset_x = x,
                .block_offset_y = y,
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
            .mode = PPA_TRANS_MODE_BLOCKING,
        };
        const esp_err_t hw_err = ppa_do_fill(s_fill_client, &cfg);
        if (hw_err == ESP_OK) {
            invalidate_window_m2c(dst, dst_capacity, pic_w, y, h, dst_align);
            return XIAOTAI_OK;
        }
    }

    /* Fallback CPU fill + C2M flush so PSRAM stays coherent for subsequent PPA ops. */
    if (x == 0U && w == pic_w && color_rgb565 == 0U) {
        memset(dst + (size_t)y * pic_w * 2U, 0, (size_t)h * pic_w * 2U);
    } else {
        for (uint16_t row = 0U; row < h; ++row) {
            uint16_t *line = (uint16_t *)(dst + ((size_t)(y + row) * pic_w + x) * 2U);
            for (uint16_t col = 0U; col < w; ++col) line[col] = color_rgb565;
        }
    }
    flush_window_c2m(dst, dst_capacity, pic_w, y, h, dst_align);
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

xiaotai_err_t xt_ppa_prewarm(void)
{
    xiaotai_err_t err = ensure_lock();
    if (err != XIAOTAI_OK) return err;
    if (!xiaotai_mutex_lock(&s_ppa_lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_TIMEOUT;
    err = ensure_clients_locked();
    xiaotai_mutex_unlock(&s_ppa_lock);
    return err;
}

xiaotai_err_t xt_ppa_srm_rgb565(const xt_ppa_srm_rgb565_t *op)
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

    const bool sideways = (op->ccw_qturns == 1U || op->ccw_qturns == 3U);
    const uint32_t target_for_x = sideways ? op->dst_h : op->dst_w;
    const uint32_t target_for_y = sideways ? op->dst_w : op->dst_h;
    float scale_x = 1.0f;
    float scale_y = 1.0f;
    uint32_t scaled_x = 0U;
    uint32_t scaled_y = 0U;
    if (!compute_srm_scale(op->src_w, target_for_x, &scale_x, &scaled_x) ||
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

    xiaotai_err_t err = ensure_lock();
    if (err != XIAOTAI_OK) return err;
    if (!xiaotai_mutex_lock(&s_ppa_lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_TIMEOUT;

    err = ensure_clients_locked();
    if (err != XIAOTAI_OK) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return err;
    }

    size_t dst_align = 0U;
    if (!valid_dst_buffer(op->dst, op->dst_capacity, &dst_align)) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    /* ESP-IDF ppa_srm.c / ppa_fill.c execute DIR_M2C invalidation (without C2M
     * writeback) on the full cache-line-aligned row span covering the written
     * destination rows. Flush C2M first across [dst_y, dst_y + flush_h) whenever
     * the caller marks CPU-dirty pixels OR SRM / uncovered-band fills do not
     * completely overwrite every byte in the aligned row span. */
    const uint32_t flush_h =
        (op->clear_uncovered_dst && actual_out_h < op->dst_h) ? op->dst_h : actual_out_h;
    bool dst_pre_flushed = false;
    if (dst_align > 0U) {
        const bool srm_partial_or_unaligned =
            window_needs_c2m_pre_flush(op->dst_pic_w, op->dst_x, op->dst_y,
                                       (uint16_t)actual_out_w, (uint16_t)actual_out_h, dst_align);
        const bool clear_partial_or_unaligned =
            op->clear_uncovered_dst &&
            window_needs_c2m_pre_flush(op->dst_pic_w, op->dst_x, op->dst_y,
                                       op->dst_w, op->dst_h, dst_align);
        if (op->flush_dst_before || srm_partial_or_unaligned || clear_partial_or_unaligned) {
            flush_window_c2m(op->dst, op->dst_capacity, op->dst_pic_w, op->dst_y, flush_h, dst_align);
            dst_pre_flushed = true;
        }
    }

    const ppa_srm_oper_config_t cfg = {
        .in = {
            .buffer = op->src,
            .pic_w = op->src_pic_w,
            .pic_h = op->src_pic_h,
            .block_w = op->src_w,
            .block_h = op->src_h,
            .block_offset_x = op->src_x,
            .block_offset_y = op->src_y,
            .srm_cm = PPA_SRM_COLOR_MODE_RGB565,
        },
        .out = {
            .buffer = op->dst,
            .buffer_size = op->dst_capacity,
            .pic_w = op->dst_pic_w,
            .pic_h = op->dst_pic_h,
            .block_offset_x = op->dst_x,
            .block_offset_y = op->dst_y,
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
        .mode = PPA_TRANS_MODE_BLOCKING,
    };

    const esp_err_t hw_err = ppa_do_scale_rotate_mirror(s_srm_client, &cfg);
    err = map_esp_err(hw_err);
    if (err == XIAOTAI_OK) {
        invalidate_window_m2c(op->dst, op->dst_capacity, op->dst_pic_w, op->dst_y, actual_out_h, dst_align);
        if (op->clear_uncovered_dst) {
            if (actual_out_w < op->dst_w) {
                err = fill_rgb565_locked(op->dst, op->dst_capacity, op->dst_pic_w, op->dst_pic_h,
                                         (uint16_t)(op->dst_x + actual_out_w), op->dst_y,
                                         (uint16_t)(op->dst_w - actual_out_w), (uint16_t)actual_out_h,
                                         0U, dst_align, dst_pre_flushed);
            }
            if (err == XIAOTAI_OK && actual_out_h < op->dst_h) {
                err = fill_rgb565_locked(op->dst, op->dst_capacity, op->dst_pic_w, op->dst_pic_h,
                                         op->dst_x, (uint16_t)(op->dst_y + actual_out_h),
                                         op->dst_w, (uint16_t)(op->dst_h - actual_out_h),
                                         0U, dst_align, dst_pre_flushed);
            }
        }
        if (err == XIAOTAI_OK) {
            if (op->actual_out_w) *op->actual_out_w = (uint16_t)actual_out_w;
            if (op->actual_out_h) *op->actual_out_h = (uint16_t)actual_out_h;
        }
    }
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

    xiaotai_err_t err = ensure_lock();
    if (err != XIAOTAI_OK) return err;
    if (!xiaotai_mutex_lock(&s_ppa_lock, XIAOTAI_WAIT_FOREVER)) return XIAOTAI_ERR_TIMEOUT;

    err = ensure_clients_locked();
    if (err != XIAOTAI_OK) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return err;
    }

    size_t dst_align = 0U;
    if (!valid_dst_buffer(dst, dst_capacity, &dst_align)) {
        xiaotai_mutex_unlock(&s_ppa_lock);
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }

    err = fill_rgb565_locked(dst, dst_capacity, pic_w, pic_h, x, y, w, h, color_rgb565, dst_align, false);
    xiaotai_mutex_unlock(&s_ppa_lock);
    return err;
}

#ifdef XIAOTAI_PPA_TEST
void xt_ppa_test_reset(void);
void xt_ppa_test_reset(void)
{
    if (atomic_load_explicit(&s_lock_state, memory_order_acquire) == PPA_LOCK_READY) {
        if (xiaotai_mutex_lock(&s_ppa_lock, XIAOTAI_WAIT_FOREVER)) {
            s_srm_client = NULL;
            s_fill_client = NULL;
            s_int_align = 0U;
            s_ext_align = 0U;
            s_int_align_ready = false;
            s_ext_align_ready = false;
            xiaotai_mutex_unlock(&s_ppa_lock);
        }
        xiaotai_mutex_deinit(&s_ppa_lock);
        atomic_store_explicit(&s_lock_state, PPA_LOCK_UNINIT, memory_order_release);
    }
}
#endif
