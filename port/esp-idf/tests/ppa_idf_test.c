// SPDX-License-Identifier: MIT
/* Host regression suite for port/esp-idf/ppa_idf.c:
 *   1. P1-1: 1:1 rotation for small dirty rects (< 16px) emits exact 1.0f scale
 *      (never stretched to 1.0625x), and integer multiples (e.g. 10 -> 20) stay exact.
 *   2. P0-1: 1/16 scale quantization (480x288 -> 800x480 actual 780x468;
 *      480x854 -> 268x480 actual 240x480) exposes actual_out_w/h, rejects when
 *      require_exact_dst=true, and zeroes uncovered right/bottom bands when
 *      clear_uncovered_dst=true (both via HW ppa_do_fill and CPU fallback + C2M).
 *   3. P0-1: Cache coherency ordering: C2M writeback executes strictly BEFORE
 *      ppa_do_scale_rotate_mirror() whenever flush_dst_before=true or the target
 *      window is partial/unaligned, preventing ESP-IDF ppa_srm.c's DIR_M2C from
 *      discarding CPU-dirty calloc/memset borders; M2C runs after SRM. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "ppa_internal.h"
#include "xiaotai/port/os.h"
#include "xiaotai_os_host.h"
#include "xiaotai_mem_host.h"
#include "driver/ppa.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_memory_utils.h"
#include "esp_private/esp_cache_private.h"
#include "hal/ppa_ll.h"

#include <assert.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void xt_ppa_test_reset(void);
extern unsigned xt_ppa_test_lock_timeouts(void);

struct ppa_client_s {
    ppa_operation_t oper_type;
    ppa_event_callbacks_t callbacks;
    void *data;
};

static struct ppa_client_s s_srm_stub = {.oper_type = PPA_OPERATION_SRM};
static struct ppa_client_s s_fill_stub = {.oper_type = PPA_OPERATION_FILL};

typedef enum {
    EV_C2M = 1,
    EV_M2C = 2,
    EV_SRM = 3,
    EV_FILL = 4,
} trace_kind_t;

typedef struct {
    trace_kind_t kind;
    uintptr_t addr;
    size_t size;
    uint32_t x, y, w, h;
} trace_ev_t;

static trace_ev_t s_trace[64];
static size_t s_trace_len;
static ppa_srm_oper_config_t s_last_srm;
static esp_err_t s_fill_err = ESP_OK;
static esp_err_t s_int_align_err = ESP_OK;
static esp_err_t s_ext_align_err = ESP_OK;
static size_t s_mock_int_align = 64U;
static size_t s_mock_ext_align = 128U;
static bool s_dst_is_ext = true;

static bool s_defer, s_contend;
static unsigned s_submits;
static esp_err_t s_submit_err;
static void *s_fill_output;

bool __real_xiaotai_mutex_lock(xiaotai_mutex_t *, uint32_t);
bool __wrap_xiaotai_mutex_lock(xiaotai_mutex_t *lock, uint32_t ms)
{
    if (s_contend) {
        assert(ms > 0 && ms <= 80);
        xiaotai_os_host_advance_us(ms * 1000);
        return false;
    }
    return __real_xiaotai_mutex_lock(lock, ms);
}

esp_err_t ppa_client_register_event_callbacks(ppa_client_handle_t client, const ppa_event_callbacks_t *cbs)
{
    client->callbacks = *cbs;
    return ESP_OK;
}

esp_err_t ppa_unregister_client(ppa_client_handle_t client)
{
    client->callbacks = (ppa_event_callbacks_t){0};
    return ESP_OK;
}

static void done(ppa_client_handle_t client)
{
    assert(client->callbacks.on_trans_done);
    client->callbacks.on_trans_done(client, NULL, client->data);
}

static void trace_reset(void)
{
    s_trace_len = 0U;
    memset(&s_last_srm, 0, sizeof(s_last_srm));
}

static void trace_push(trace_ev_t ev)
{
    if (s_trace_len < sizeof(s_trace) / sizeof(s_trace[0])) {
        s_trace[s_trace_len++] = ev;
    }
}

esp_err_t esp_cache_get_alignment(uint32_t heap_caps, size_t *out_alignment)
{
    if (!out_alignment) return ESP_ERR_INVALID_ARG;
    if (heap_caps & MALLOC_CAP_SPIRAM) {
        if (s_ext_align_err != ESP_OK) return s_ext_align_err;
        *out_alignment = s_mock_ext_align;
        return ESP_OK;
    }
    if (s_int_align_err != ESP_OK) return s_int_align_err;
    *out_alignment = s_mock_int_align;
    return ESP_OK;
}

bool esp_ptr_internal(const void *p)
{
    return p != NULL && !s_dst_is_ext;
}

bool esp_ptr_external_ram(const void *p)
{
    return p != NULL && s_dst_is_ext;
}

esp_err_t esp_cache_msync(void *addr, size_t size, int flags)
{
    const size_t align = s_dst_is_ext ? 128U : 64U;
    assert(((uintptr_t)addr & (align - 1U)) == 0U);
    assert(size > 0U && (size & (align - 1U)) == 0U);
    if (flags & ESP_CACHE_MSYNC_FLAG_DIR_C2M) {
        trace_push((trace_ev_t){.kind = EV_C2M, .addr = (uintptr_t)addr, .size = size});
    }
    if (flags & ESP_CACHE_MSYNC_FLAG_DIR_M2C) {
        trace_push((trace_ev_t){.kind = EV_M2C, .addr = (uintptr_t)addr, .size = size});
    }
    return ESP_OK;
}

esp_err_t ppa_register_client(const ppa_client_config_t *config, ppa_client_handle_t *ret_client)
{
    if (!config || !ret_client) return ESP_ERR_INVALID_ARG;
    if (config->oper_type == PPA_OPERATION_SRM) {
        *ret_client = &s_srm_stub;
        return ESP_OK;
    }
    if (config->oper_type == PPA_OPERATION_FILL) {
        *ret_client = &s_fill_stub;
        return ESP_OK;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t ppa_client, const ppa_srm_oper_config_t *config)
{
    assert(ppa_client == &s_srm_stub && config);
    s_last_srm = *config;
    ++s_submits;
    if (s_submit_err) return s_submit_err;
    ppa_client->data = config->user_data;

    const uint32_t sx_int = (uint32_t)config->scale_x;
    const uint32_t sx_frag = (uint32_t)(config->scale_x * PPA_LL_SRM_SCALING_FRAG_MAX) &
                             (PPA_LL_SRM_SCALING_FRAG_MAX - 1U);
    const uint32_t sy_int = (uint32_t)config->scale_y;
    const uint32_t sy_frag = (uint32_t)(config->scale_y * PPA_LL_SRM_SCALING_FRAG_MAX) &
                             (PPA_LL_SRM_SCALING_FRAG_MAX - 1U);
    const bool sideways = (config->rotation_angle == PPA_SRM_ROTATION_ANGLE_90 ||
                           config->rotation_angle == PPA_SRM_ROTATION_ANGLE_270);
    const uint32_t new_w = sideways
                               ? (sy_int * config->in.block_h + (sy_frag * config->in.block_h) / PPA_LL_SRM_SCALING_FRAG_MAX)
                               : (sx_int * config->in.block_w + (sx_frag * config->in.block_w) / PPA_LL_SRM_SCALING_FRAG_MAX);
    const uint32_t new_h = sideways
                               ? (sx_int * config->in.block_w + (sx_frag * config->in.block_w) / PPA_LL_SRM_SCALING_FRAG_MAX)
                               : (sy_int * config->in.block_h + (sy_frag * config->in.block_h) / PPA_LL_SRM_SCALING_FRAG_MAX);
    assert(new_w > 0U && new_h > 0U);
    assert(config->out.block_offset_x + new_w <= config->out.pic_w);
    assert(config->out.block_offset_y + new_h <= config->out.pic_h);

    /* Stamp written pixels with 0x5555 so test can distinguish SRM-written vs untouched/filled. */
    uint16_t *out = (uint16_t *)config->out.buffer;
    for (uint32_t y = 0U; y < new_h; ++y) {
        for (uint32_t x = 0U; x < new_w; ++x) {
            out[(size_t)(config->out.block_offset_y + y) * config->out.pic_w +
                (config->out.block_offset_x + x)] = 0x5555U;
        }
    }
    trace_push((trace_ev_t){
        .kind = EV_SRM,
        .x = config->out.block_offset_x,
        .y = config->out.block_offset_y,
        .w = new_w,
        .h = new_h,
    });
    if (!s_defer && config->mode == PPA_TRANS_MODE_NON_BLOCKING) done(ppa_client);
    return ESP_OK;
}

esp_err_t ppa_do_fill(ppa_client_handle_t ppa_client, const ppa_fill_oper_config_t *config)
{
    assert(ppa_client == &s_fill_stub && config);
    ++s_submits;
    ppa_client->data = config->user_data;
    s_fill_output = config->out.buffer;
    if (s_fill_err != ESP_OK) return s_fill_err;
    const uint16_t color = (uint16_t)(((config->fill_argb_color.r >> 3U) << 11U) |
                                      ((config->fill_argb_color.g >> 2U) << 5U) |
                                      (config->fill_argb_color.b >> 3U));
    uint16_t *out = (uint16_t *)config->out.buffer;
    for (uint32_t y = 0U; y < config->fill_block_h; ++y) {
        for (uint32_t x = 0U; x < config->fill_block_w; ++x) {
            out[(size_t)(config->out.block_offset_y + y) * config->out.pic_w +
                (config->out.block_offset_x + x)] = color;
        }
    }
    trace_push((trace_ev_t){
        .kind = EV_FILL,
        .x = config->out.block_offset_x,
        .y = config->out.block_offset_y,
        .w = config->fill_block_w,
        .h = config->fill_block_h,
    });
    if (!s_defer && config->mode == PPA_TRANS_MODE_NON_BLOCKING) done(ppa_client);
    return ESP_OK;
}

static uint16_t *alloc_aligned_buf(size_t bytes, size_t *cap_out, void **raw_out)
{
    const size_t align = 128U;
    const size_t cap = (bytes + align - 1U) & ~(align - 1U);
    void *raw = calloc(1U, cap + align);
    assert(raw != NULL);
    const uintptr_t p = ((uintptr_t)raw + align - 1U) & ~(uintptr_t)(align - 1U);
    *cap_out = cap;
    *raw_out = raw;
    return (uint16_t *)p;
}

static void test_small_1to1_and_exact_multiples(void)
{
    size_t src_cap = 0U, dst_cap = 0U;
    void *src_raw = NULL, *dst_raw = NULL;
    uint16_t *src = alloc_aligned_buf(64U * 64U * 2U, &src_cap, &src_raw);
    uint16_t *dst = alloc_aligned_buf(64U * 64U * 2U, &dst_cap, &dst_raw);

    /* P1-1: < 16px 1:1 rotation MUST produce exact scale=1.0f, never 1.0625x. */
    const uint16_t small_dims[] = {1U, 2U, 3U, 7U, 8U, 12U, 15U, 16U, 24U};
    for (size_t i = 0U; i < sizeof(small_dims) / sizeof(small_dims[0]); ++i) {
        const uint16_t w = small_dims[i];
        const uint16_t h = (uint16_t)(small_dims[(i + 3U) % (sizeof(small_dims) / sizeof(small_dims[0]))]);
        for (uint8_t rot = 0U; rot < 4U; ++rot) {
            const bool sw = (rot == 1U || rot == 3U);
            const uint16_t dw = sw ? h : w;
            const uint16_t dh = sw ? w : h;
            uint16_t aw = 0U, ah = 0U;
            trace_reset();
            const xt_ppa_srm_rgb565_t op = {
                .src = (const uint8_t *)src,
                .src_stride_bytes = (uint32_t)w * 2U,
                .src_pic_w = w,
                .src_pic_h = h,
                .src_w = w,
                .src_h = h,
                .dst = (uint8_t *)dst,
                .dst_capacity = (uint32_t)dst_cap,
                .dst_pic_w = dw,
                .dst_pic_h = dh,
                .dst_w = dw,
                .dst_h = dh,
                .ccw_qturns = rot,
                .require_exact_dst = true,
                .actual_out_w = &aw,
                .actual_out_h = &ah,
            };
            assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_OK);
            assert(s_last_srm.scale_x == 1.0f && s_last_srm.scale_y == 1.0f);
            assert(aw == dw && ah == dh);
        }
    }

    /* Exact integer multiple 10 -> 20 MUST NOT overshoot to q=33 (2.0625x). */
    {
        uint16_t aw = 0U, ah = 0U;
        trace_reset();
        const xt_ppa_srm_rgb565_t op = {
            .src = (const uint8_t *)src,
            .src_stride_bytes = 20U,
            .src_pic_w = 10U,
            .src_pic_h = 10U,
            .src_w = 10U,
            .src_h = 10U,
            .dst = (uint8_t *)dst,
            .dst_capacity = (uint32_t)dst_cap,
            .dst_pic_w = 20U,
            .dst_pic_h = 20U,
            .dst_w = 20U,
            .dst_h = 20U,
            .require_exact_dst = true,
            .actual_out_w = &aw,
            .actual_out_h = &ah,
        };
        assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_OK);
        const uint32_t qx = (uint32_t)(s_last_srm.scale_x * 16.0f);
        const uint32_t qy = (uint32_t)(s_last_srm.scale_y * 16.0f);
        assert(qx == 32U && qy == 32U && aw == 20U && ah == 20U);
    }

    free(src_raw);
    free(dst_raw);
}

static void test_quantization_uncovered_bands_and_cache_order(void)
{
    size_t src_cap = 0U, dst_cap = 0U;
    void *src_raw = NULL, *dst_raw = NULL;
    uint16_t *src = alloc_aligned_buf(480U * 854U * 2U, &src_cap, &src_raw);
    uint16_t *dst = alloc_aligned_buf(800U * 480U * 2U, &dst_cap, &dst_raw);

    /* Case 1: 480x288 -> 800x480 (1/16 quantized to 780x468).
     * require_exact_dst=true MUST reject before touching hardware. */
    trace_reset();
    xt_ppa_srm_rgb565_t op = {
        .src = (const uint8_t *)src,
        .src_stride_bytes = 480U * 2U,
        .src_pic_w = 480U,
        .src_pic_h = 288U,
        .src_w = 480U,
        .src_h = 288U,
        .dst = (uint8_t *)dst,
        .dst_capacity = (uint32_t)dst_cap,
        .dst_pic_w = 800U,
        .dst_pic_h = 480U,
        .dst_w = 800U,
        .dst_h = 480U,
        .require_exact_dst = true,
    };
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(s_trace_len == 0U);

    /* Case 2: same 480x288 -> 800x480 with clear_uncovered_dst=true, pre-seeded with garbage. */
    for (size_t i = 0U; i < 800U * 480U; ++i) dst[i] = 0xBEEFU;
    uint16_t aw = 0U, ah = 0U;
    trace_reset();
    op.require_exact_dst = false;
    op.clear_uncovered_dst = true;
    op.flush_dst_before = false; /* even with false, partial_or_unaligned (780 < 800) forces C2M! */
    op.actual_out_w = &aw;
    op.actual_out_h = &ah;
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_OK);
    assert(aw == 780U && ah == 468U);
    /* Verify strict cache order: C2M BEFORE SRM, then M2C, then right+bottom fills! */
    assert(s_trace_len >= 5U);
    assert(s_trace[0].kind == EV_C2M);
    assert(s_trace[1].kind == EV_SRM && s_trace[1].w == 780U && s_trace[1].h == 468U);
    assert(s_trace[2].kind == EV_M2C);
    /* Right band (780, 0, 20, 468) and bottom band (0, 468, 800, 12) filled to 0x0000. */
    assert(dst[0] == 0x5555U);
    assert(dst[779] == 0x5555U);
    assert(dst[780] == 0x0000U);
    assert(dst[799] == 0x0000U);
    assert(dst[467U * 800U + 779U] == 0x5555U);
    assert(dst[467U * 800U + 780U] == 0x0000U);
    assert(dst[468U * 800U + 0U] == 0x0000U);
    assert(dst[479U * 800U + 799U] == 0x0000U);

    /* Case 3: WeChat portrait 480x854 -> 268x480 centered at dst_x=266 in 800x480 (actual 240x480). */
    for (size_t i = 0U; i < 800U * 480U; ++i) dst[i] = 0x1111U;
    /* Pre-fill borders [0..266) and [534..800) with 0x2222 to verify they are NOT clobbered. */
    for (uint32_t y = 0U; y < 480U; ++y) {
        for (uint32_t x = 0U; x < 266U; ++x) dst[y * 800U + x] = 0x2222U;
        for (uint32_t x = 534U; x < 800U; ++x) dst[y * 800U + x] = 0x2222U;
    }
    trace_reset();
    xt_ppa_srm_rgb565_t portrait = {
        .src = (const uint8_t *)src,
        .src_stride_bytes = 480U * 2U,
        .src_pic_w = 480U,
        .src_pic_h = 854U,
        .src_w = 480U,
        .src_h = 854U,
        .dst = (uint8_t *)dst,
        .dst_capacity = (uint32_t)dst_cap,
        .dst_pic_w = 800U,
        .dst_pic_h = 480U,
        .dst_x = 266U,
        .dst_y = 0U,
        .dst_w = 268U,
        .dst_h = 480U,
        .flush_dst_before = true,
        .clear_uncovered_dst = true,
        .actual_out_w = &aw,
        .actual_out_h = &ah,
    };
    assert(xt_ppa_srm_rgb565(&portrait) == XIAOTAI_OK);
    assert(aw == 240U && ah == 480U);
    assert(s_trace[0].kind == EV_C2M);
    assert(s_trace[1].kind == EV_SRM && s_trace[1].x == 266U && s_trace[1].w == 240U && s_trace[1].h == 480U);
    assert(s_trace[2].kind == EV_M2C);
    assert(s_trace[3].kind == EV_FILL && s_trace[3].x == 506U && s_trace[3].w == 28U && s_trace[3].h == 480U);
    /* Left/right outer borders untouched, video written in [266..506), uncovered [506..534) zeroed! */
    assert(dst[265U] == 0x2222U);
    assert(dst[266U] == 0x5555U);
    assert(dst[505U] == 0x5555U);
    assert(dst[506U] == 0x0000U);
    assert(dst[533U] == 0x0000U);
    assert(dst[534U] == 0x2222U);

    /* Case 4: CPU fallback inside clear_uncovered_dst when ppa_do_fill fails -> CPU zero + C2M! */
    for (size_t i = 0U; i < 800U * 480U; ++i) dst[i] = 0xCAFEU;
    s_fill_err = ESP_FAIL;
    trace_reset();
    assert(xt_ppa_srm_rgb565(&portrait) == XIAOTAI_OK);
    s_fill_err = ESP_OK;
    assert(dst[506U] == 0x0000U && dst[533U] == 0x0000U);
    assert(s_trace[s_trace_len - 1U].kind == EV_C2M);

    /* Case 5: Full-strip aligned 1:1 rotation (live_display_present path) skips redundant C2M. */
    trace_reset();
    const xt_ppa_srm_rgb565_t strip_rot = {
        .src = (const uint8_t *)src,
        .src_stride_bytes = 800U * 2U,
        .src_pic_w = 800U,
        .src_pic_h = 16U,
        .src_w = 800U,
        .src_h = 16U,
        .dst = (uint8_t *)dst,
        .dst_capacity = (uint32_t)dst_cap,
        .dst_pic_w = 16U,
        .dst_pic_h = 800U,
        .dst_w = 16U,
        .dst_h = 800U,
        .ccw_qturns = 1U,
        .flush_dst_before = false,
        .require_exact_dst = true,
    };
    assert(xt_ppa_srm_rgb565(&strip_rot) == XIAOTAI_OK);
    assert(s_trace_len == 2U && s_trace[0].kind == EV_SRM && s_trace[1].kind == EV_M2C);

    /* Case 6 (P1 regression): SRM with clear_uncovered_dst && actual_out_h < dst_h
     * MUST flush the FULL [dst_y, dst_y + dst_h) span C2M before SRM+bottom-band fill
     * (not only actual_out_h) so adjacent CPU-dirty border pixels on the bottom band
     * are never discarded by bottom-band DIR_M2C invalidation. */
    trace_reset();
    op.require_exact_dst = false;
    op.clear_uncovered_dst = true;
    op.flush_dst_before = false;
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_OK);
    assert(aw == 780U && ah == 468U);
    assert(s_trace[0].kind == EV_C2M);
    assert(s_trace[0].addr == (uintptr_t)s_last_srm.out.buffer && s_last_srm.out.buffer != dst);
    assert(s_trace[0].size == (size_t)480U * 800U * 2U);

    /* Also when SRM rows [0, 468) are full-width & cache-line aligned, an odd
     * dst_h=479 leaves bottom-band fill ending mid-cache-line at row 479, which
     * MUST trigger C2M pre-flush before SRM + bottom fill. */
    trace_reset();
    const xt_ppa_srm_rgb565_t odd_bottom = {
        .src = (const uint8_t *)src,
        .src_stride_bytes = 800U * 2U,
        .src_pic_w = 800U,
        .src_pic_h = 288U,
        .src_w = 800U,
        .src_h = 288U,
        .dst = (uint8_t *)dst,
        .dst_capacity = (uint32_t)dst_cap,
        .dst_pic_w = 800U,
        .dst_pic_h = 480U,
        .dst_x = 0U,
        .dst_y = 0U,
        .dst_w = 800U,
        .dst_h = 479U,
        .flush_dst_before = false,
        .clear_uncovered_dst = true,
        .actual_out_w = &aw,
        .actual_out_h = &ah,
    };
    assert(xt_ppa_srm_rgb565(&odd_bottom) == XIAOTAI_OK);
    assert(aw == 800U && ah == 468U);
    assert(s_trace[0].kind == EV_C2M);
    assert(s_trace[0].addr == (uintptr_t)s_last_srm.out.buffer && s_last_srm.out.buffer != dst);
    assert(s_trace[0].size >= (size_t)479U * 800U * 2U);

    free(src_raw);
    free(dst_raw);
}

static void test_fill_cache_coherency_and_align_errors(void)
{
    size_t dst_cap = 0U;
    void *dst_raw = NULL;
    uint16_t *dst = alloc_aligned_buf(800U * 480U * 2U, &dst_cap, &dst_raw);

    /* P1 regression: partial-width hardware fill MUST flush C2M before ppa_do_fill
     * and invalidate M2C after, preserving neighboring CPU-dirty pixels on the same
     * cache lines. */
    for (size_t i = 0U; i < 800U * 480U; ++i) dst[i] = 0x2222U;
    trace_reset();
    assert(xt_ppa_fill_rgb565((uint8_t *)dst, (uint32_t)dst_cap, 800U, 480U,
                              100U, 10U, 200U, 20U, 0xF800U) == XIAOTAI_OK);
    assert(s_trace_len == 3U);
    assert(s_trace[0].kind == EV_C2M);
    assert(s_trace[1].kind == EV_FILL && s_trace[1].x == 100U && s_trace[1].y == 10U &&
           s_trace[1].w == 200U && s_trace[1].h == 20U);
    assert(s_trace[2].kind == EV_M2C);
    assert(s_trace[0].addr == s_trace[2].addr && s_trace[0].size == s_trace[2].size);
    assert(dst[10U * 800U + 99U] == 0x2222U);
    assert(dst[10U * 800U + 100U] == 0xF800U);
    assert(dst[10U * 800U + 299U] == 0xF800U);
    assert(dst[10U * 800U + 300U] == 0x2222U);

    /* Full-width fill starting on an unaligned row boundary (y=1 -> off=1600,
     * 1600 % 128 == 64) shares a cache line with row 0 -> MUST pre-flush C2M. */
    trace_reset();
    assert(xt_ppa_fill_rgb565((uint8_t *)dst, (uint32_t)dst_cap, 800U, 480U,
                              0U, 1U, 800U, 1U, 0x07E0U) == XIAOTAI_OK);
    assert(s_trace_len == 3U);
    assert(s_trace[0].kind == EV_C2M);
    assert(s_trace[1].kind == EV_FILL);
    assert(s_trace[2].kind == EV_M2C);
    assert(s_trace[0].addr == s_trace[2].addr && s_trace[0].size == s_trace[2].size);

    /* Full-width, cache-line-aligned fill (y=0, h=2 -> 3200 = 25 * 128) skips C2M. */
    trace_reset();
    assert(xt_ppa_fill_rgb565((uint8_t *)dst, (uint32_t)dst_cap, 800U, 480U,
                              0U, 0U, 800U, 2U, 0x001FU) == XIAOTAI_OK);
    assert(s_trace_len == 2U && s_trace[0].kind == EV_FILL && s_trace[1].kind == EV_M2C);

    /* P2 regression: esp_cache_get_alignment() failure MUST NOT latch alignment=0
     * and silently disable alignment validation & cache msync. */
    xt_ppa_test_reset();
    s_ext_align_err = ESP_ERR_INVALID_STATE;
    assert(xt_ppa_prewarm() == XIAOTAI_ERR_INVALID_STATE);
    assert(xt_ppa_fill_rgb565((uint8_t *)dst, (uint32_t)dst_cap, 800U, 480U,
                              0U, 0U, 16U, 16U, 0x1234U) == XIAOTAI_ERR_INVALID_STATE);
    s_ext_align_err = ESP_OK;
    assert(xt_ppa_prewarm() == XIAOTAI_OK);
    /* Unaligned dst pointer must STILL be rejected after recovery (alignment == 128, not 0). */
    assert(xt_ppa_fill_rgb565((uint8_t *)dst + 2U, (uint32_t)dst_cap - 128U, 16U, 16U,
                              0U, 0U, 16U, 16U, 0x1234U) == XIAOTAI_ERR_NOT_SUPPORTED);

    /* Internal alignment query failure also must not latch 0. */
    xt_ppa_test_reset();
    s_int_align_err = ESP_FAIL;
    assert(xt_ppa_prewarm() == XIAOTAI_FAIL);
    s_int_align_err = ESP_OK;
    assert(xt_ppa_prewarm() == XIAOTAI_OK);
    s_dst_is_ext = false;
    assert(xt_ppa_fill_rgb565((uint8_t *)dst + 2U, (uint32_t)dst_cap - 64U, 16U, 16U,
                              0U, 0U, 16U, 16U, 0x1234U) == XIAOTAI_ERR_NOT_SUPPORTED);
    s_dst_is_ext = true;

    /* PSRAM-less target (SPIRAM alignment returns ESP_ERR_NOT_SUPPORTED): internal
     * RAM still works with real 64B alignment, while external RAM is cleanly rejected. */
    xt_ppa_test_reset();
    s_ext_align_err = ESP_ERR_NOT_SUPPORTED;
    assert(xt_ppa_prewarm() == XIAOTAI_OK);
    s_dst_is_ext = true;
    assert(xt_ppa_fill_rgb565((uint8_t *)dst, (uint32_t)dst_cap, 16U, 16U,
                              0U, 0U, 16U, 16U, 0x1234U) == XIAOTAI_ERR_NOT_SUPPORTED);
    s_dst_is_ext = false;
    trace_reset();
    assert(xt_ppa_fill_rgb565((uint8_t *)dst, (uint32_t)dst_cap, 800U, 480U,
                              10U, 10U, 20U, 20U, 0x1234U) == XIAOTAI_OK);
    assert(s_trace_len == 3U && s_trace[0].kind == EV_C2M && s_trace[1].kind == EV_FILL &&
           s_trace[2].kind == EV_M2C);
    s_ext_align_err = ESP_OK;
    s_dst_is_ext = true;

    /* Non-power-of-two alignment from buggy driver must be rejected, not latched. */
    xt_ppa_test_reset();
    s_mock_ext_align = 48U;
    assert(xt_ppa_prewarm() == XIAOTAI_FAIL);
    s_mock_ext_align = 128U;
    assert(xt_ppa_prewarm() == XIAOTAI_OK);

    free(dst_raw);
}

static void test_timeout_and_late_done(void)
{
    _Alignas(128) uint16_t src[64] = {0x1234}, dst[64] = {0xaaaa};
    xt_ppa_srm_rgb565_t op = {
        .src = (uint8_t *)src, .src_stride_bytes = 16, .src_pic_w = 8, .src_pic_h = 8,
        .src_w = 8, .src_h = 8, .dst = (uint8_t *)dst, .dst_capacity = sizeof(dst),
        .dst_pic_w = 8, .dst_pic_h = 8, .dst_w = 8, .dst_h = 8,
    };
    xiaotai_mem_host_fail_nth(1);
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_ERR_NO_MEM);
    assert(!s_submits && dst[0] == 0xaaaa);
    s_defer = true;
    int64_t start = xiaotai_time_us();
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_time_us() - start < 500000);
    const uint16_t *input = s_last_srm.in.buffer;
    uint16_t *output = s_last_srm.out.buffer;
    assert(input != src && output != dst && dst[0] == 0xaaaa);
    src[0] = dst[0] = 0xbbbb;
    unsigned submits = s_submits;
    xt_ppa_test_reset(); /* even teardown must not release a pending loan */
    assert(xiaotai_mem_host_outstanding() == 1);
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_ERR_BUSY);
    assert(xt_ppa_fill_rgb565(op.dst, sizeof(dst), 8, 8, 0, 0, 8, 8, 0) == XIAOTAI_ERR_BUSY);
    assert(submits == s_submits && input[0] == 0x1234);
    output[0] = 0xeeee; /* final DMA write, after caller reused both buffers */
    assert(dst[0] == 0xbbbb);
    done(&s_srm_stub);

    /* Late completion only retires the old job, never the next one. */
    assert(xt_ppa_fill_rgb565(op.dst, sizeof(dst), 8, 8, 0, 0, 8, 8, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(s_fill_output != dst && dst[0] == 0xbbbb);
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_ERR_BUSY);
    ((uint16_t *)s_fill_output)[0] = 0xcccc;
    done(&s_fill_stub);
    s_defer = false;
    s_submit_err = ESP_FAIL;
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_FAIL && dst[0] == 0xbbbb);
    s_submit_err = ESP_OK;
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_OK && dst[0] == 0x5555);

    s_contend = true;
    assert(xt_ppa_srm_rgb565(&op) == XIAOTAI_ERR_TIMEOUT);
    assert(xt_ppa_prewarm() == XIAOTAI_ERR_TIMEOUT);
    assert(xt_ppa_fill_rgb565(op.dst, sizeof(dst), 8, 8, 0, 0, 8, 8, 0) == XIAOTAI_ERR_TIMEOUT);
    assert(xt_ppa_test_lock_timeouts() == 3);
    s_contend = false;
    assert(xt_ppa_fill_rgb565(op.dst, sizeof(dst), 8, 8, 2, 1, 3, 2, 0xcafe) == XIAOTAI_OK);
    assert(dst[9] == 0x5555 && dst[10] == 0xcafe && dst[13] == 0x5555);
}

int main(void)
{
    assert(xt_ppa_prewarm() == XIAOTAI_OK);
    test_timeout_and_late_done();
    test_small_1to1_and_exact_multiples();
    test_quantization_uncovered_bands_and_cache_order();
    test_fill_cache_coherency_and_align_errors();
    xt_ppa_test_reset();
    assert(xiaotai_mem_host_outstanding() == 0);
    puts("port_ppa_idf: ok");
    return 0;
}
