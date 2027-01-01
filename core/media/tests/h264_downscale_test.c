// SPDX-License-Identifier: MIT
/* Issue #160 regression tests for portable O_UYY_E_VYY H.264 downscaling,
 * NO_MEM fallback (1280x960 -> 640x480 -> 320x240, 640x480 -> 320x240),
 * 16-byte BULK alignment, rollback on allocation/open failure, and 2.1 live
 * rate-control parameters while preserving SELF_TEST behavior. */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <unistd.h>
#include "encoder_internal.h"
#include "../src/encoder.h"
#include "host_check.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_video_encoder.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TEST_ROW_ASAN 1
#endif
#elif defined(__SANITIZE_ADDRESS__)
#define TEST_ROW_ASAN 1
#endif
#ifdef TEST_ROW_ASAN
#include <sanitizer/asan_interface.h>
#endif

static const uint8_t k_key_au[] = {0, 0, 0, 1, 0x67, 66, 0, 30, 0x80, 0, 0, 1, 0x68, 1, 0x80, 0, 0, 1, 0x65, 0x80};
static const uint8_t k_delta_au[] = {0, 0, 1, 0x41, 0x80};

/* ---- Allocation wrapper to verify rollback on BULK alloc failure ---- */
void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void __real_xiaotai_mem_free(void *ptr);
static atomic_int g_fail_bulk_alloc_once;
static atomic_uint g_bulk_alloc_calls;
static bool g_no_staging, g_oversize;
static void *g_tracked_scale_ptr;
static unsigned g_tracked_scale_frees;

void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (kind == XIAOTAI_MEM_BULK) {
        if (g_no_staging && size == MEDIA_VIDEO_STAGE_BYTES) return NULL;
        atomic_fetch_add(&g_bulk_alloc_calls, 1U);
        int left = atomic_load(&g_fail_bulk_alloc_once);
        while (left > 0) {
            if (atomic_compare_exchange_weak(&g_fail_bulk_alloc_once, &left, left - 1)) {
                return NULL;
            }
        }
    }
    void *ptr = __real_xiaotai_mem_alloc(kind, size);
    if (kind == XIAOTAI_MEM_BULK && size >= (size_t)320U * 240U * 3U / 2U && !g_tracked_scale_ptr) {
        g_tracked_scale_ptr = ptr;
    }
    return ptr;
}

void __wrap_xiaotai_mem_free(void *ptr)
{
    if (ptr && ptr == g_tracked_scale_ptr) {
        g_tracked_scale_ptr = NULL;
        ++g_tracked_scale_frees;
    }
    __real_xiaotai_mem_free(ptr);
}

/* ---- HAL encoder close wrapper to inject XIAOTAI_ERR_BUSY / failure ---- */
xiaotai_err_t __real_xiaotai_hal_video_encoder_close(xiaotai_hal_video_encoder_t *encoder);
static unsigned g_enc_close_calls;
static int g_enc_close_busy_count;
static bool g_enc_close_fail_once;

xiaotai_err_t __wrap_xiaotai_hal_video_encoder_close(xiaotai_hal_video_encoder_t *encoder)
{
    ++g_enc_close_calls;
    if (g_enc_close_busy_count > 0) {
        --g_enc_close_busy_count;
        return XIAOTAI_ERR_BUSY;
    }
    if (g_enc_close_fail_once) {
        g_enc_close_fail_once = false;
        (void)__real_xiaotai_hal_video_encoder_close(encoder);
        return XIAOTAI_FAIL;
    }
    return __real_xiaotai_hal_video_encoder_close(encoder);
}

/* ---- Fake camera delivering patterned O_UYY_E_VYY frames ---- */
static xiaotai_camera_desc_t g_cam_desc;
static _Alignas(16) uint8_t g_src_frame[1280U * 960U * 3U / 2U];
static size_t g_src_frame_bytes;
static uint16_t g_src_w, g_src_h, g_src_rows;
static unsigned g_borrowed, g_returned, g_cam_opens, g_cam_closes;
static const int64_t *g_custom_stamps_us;
static size_t g_custom_stamps_count;
static size_t g_custom_stamps_idx;
static uint32_t g_last_taken_ts_ms;
static bool g_external, g_last_key, g_timed;
static atomic_uint g_released, g_polls;
static atomic_bool g_extra_skip;
static atomic_int_fast64_t g_now;
static _Thread_local bool g_clock, g_scaling;

bool __wrap_xiaotai_mem_has_external(void) { return g_external; }
int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    /* Only the worker sees synthetic time. A clock read costs 10 us from
     * camera return to codec entry. The fixture adds 100/300/400 us for
     * borrow, encode and delivery, independent of host scheduling. */
    if (!g_clock) return __real_xiaotai_time_us();
    return atomic_fetch_add(&g_now, g_scaling ? 10 : 0);
}

static void fill_ouyy_evyy_pattern(uint8_t *buf, uint16_t w, uint16_t h, uint16_t rows)
{
    const size_t stride = ((size_t)w * 3U) / 2U;
    memset(buf, 0x55, stride * rows);
    for (uint16_t y = 0; y < h; ++y) {
        uint8_t *row = buf + (size_t)y * stride;
        const bool is_u = (y & 1U) == 0U;
        for (uint16_t p = 0; p < w / 2U; ++p) {
            const uint16_t x0 = (uint16_t)(p * 2U);
            const uint16_t x1 = (uint16_t)(x0 + 1U);
            /* Deterministic, spatially varying U/V/Y patterns in valid byte range. */
            const uint8_t chroma = is_u ? (uint8_t)((32U + (p * 7U) + ((y / 2U) * 11U)) & 0xFFU)
                                        : (uint8_t)((128U + (p * 5U) + ((y / 2U) * 13U)) & 0xFFU);
            const uint8_t y0 = (uint8_t)((16U + x0 * 3U + y * 5U) & 0xFFU);
            const uint8_t y1 = (uint8_t)((16U + x1 * 3U + y * 5U) & 0xFFU);
            row[(size_t)p * 3U + 0U] = chroma;
            row[(size_t)p * 3U + 1U] = y0;
            row[(size_t)p * 3U + 2U] = y1;
        }
    }
}

static uint8_t ref_src_y(const uint8_t *src, uint16_t src_w, uint16_t x, uint16_t y)
{
    const size_t stride = ((size_t)src_w * 3U) / 2U;
    return src[(size_t)y * stride + ((size_t)(x / 2U) * 3U) + 1U + (x & 1U)];
}

static uint8_t ref_src_chroma(const uint8_t *src, uint16_t src_w, uint16_t pair_x, uint16_t row_y)
{
    const size_t stride = ((size_t)src_w * 3U) / 2U;
    return src[(size_t)row_y * stride + (size_t)pair_x * 3U];
}

static xiaotai_err_t cam_power(void *p, bool on)
{
    (void)p;
    g_clock = on && g_timed;
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_open(void *p, const xiaotai_camera_mode_t *m)
{
    (void)p;
    assert(m->width == g_src_w && m->height == g_src_h && m->format == XIAOTAI_CAMERA_YUV420_PAIRED);
    ++g_cam_opens;
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_close(void *p)
{
    (void)p;
    assert(g_borrowed == g_returned);
    ++g_cam_closes;
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_borrow(void *p, xiaotai_camera_frame_t *frame)
{
    (void)p;
    assert(g_borrowed == g_returned);
    if (g_custom_stamps_us && g_custom_stamps_idx >= g_custom_stamps_count) {
        if (!atomic_exchange(&g_extra_skip, false)) {
            atomic_fetch_add(&g_polls, 1);
            return XIAOTAI_ERR_NOT_FOUND;
        }
        --g_custom_stamps_idx; /* replay the last throttled timestamp */
    }
    const int64_t ts = g_custom_stamps_us ? g_custom_stamps_us[g_custom_stamps_idx++]
                                          : (100000LL + (int64_t)(g_borrowed + 1U) * 66667LL);
    if (g_clock) {
        atomic_fetch_add(&g_now, 100);
        g_scaling = true;
    }
    ++g_borrowed;
    *frame = (xiaotai_camera_frame_t){
        .data = g_src_frame,
        .size = g_src_frame_bytes,
        .width = g_src_w,
        .height = g_src_h,
        .rows = g_src_rows,
        .format = XIAOTAI_CAMERA_YUV420_PAIRED,
        .captured_us = ts,
    };
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_release(void *p, xiaotai_camera_frame_t *frame)
{
    (void)p;
    assert(frame->data == g_src_frame && g_borrowed == g_returned + 1U);
    g_scaling = false;
    ++g_returned;
    atomic_fetch_add(&g_released, 1);
    return XIAOTAI_OK;
}

static const xiaotai_camera_t *board_camera(void *p, size_t i)
{
    (void)p;
    static xiaotai_camera_t cam = {
        .set_power = cam_power,
        .open = cam_open,
        .close = cam_close,
        .borrow = cam_borrow,
        .release = cam_release,
    };
    cam.desc = g_cam_desc;
    return i ? NULL : &cam;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t ops = {.camera = board_camera};
    return &ops;
}

/* ---- Fake H.264 encoder capturing open configs and encoded frames ---- */
static xiaotai_h264_config_t g_open_cfgs[4];
static unsigned g_open_attempts;
static unsigned g_open_succeeds;
static unsigned g_finishes;
static int g_fail_open_nomem_count;
static int g_device_token;
static bool g_jpeg_available;
static unsigned g_jpeg_opens;
static unsigned g_jpeg_finishes;
static int g_jpeg_token;

static uint8_t g_captured_frame[640U * 480U * 3U / 2U];
static uint16_t g_cap_w, g_cap_h, g_cap_rows;
static size_t g_cap_size;
static bool g_cap_aligned_16;
static unsigned g_encode_count;

bool xiaotai_h264_available(void) { return true; }
bool xiaotai_jpeg_available(void) { return g_jpeg_available; }

xiaotai_err_t xiaotai_h264_open(const xiaotai_h264_config_t *c, xiaotai_h264_encoder_t **out)
{
    assert(c && out);
    if (g_open_attempts < 4U) g_open_cfgs[g_open_attempts] = *c;
    ++g_open_attempts;
    if (g_fail_open_nomem_count > 0) {
        --g_fail_open_nomem_count;
        return XIAOTAI_ERR_NO_MEM;
    }
    ++g_open_succeeds;
    *out = (xiaotai_h264_encoder_t *)&g_device_token;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_h264_encode(xiaotai_h264_encoder_t *e, const xiaotai_camera_frame_t *f, bool force,
                                  xiaotai_h264_packet_t *p)
{
    (void)force;
    assert((void *)e == &g_device_token);
    assert(f && f->data && f->format == XIAOTAI_CAMERA_YUV420_PAIRED);
    g_cap_w = f->width;
    g_cap_h = f->height;
    g_cap_rows = f->rows;
    g_cap_size = f->size;
    g_cap_aligned_16 = (((uintptr_t)f->data & 15U) == 0U);
    if (f->size <= sizeof g_captured_frame) {
        memcpy(g_captured_frame, f->data, f->size);
    }
    if (g_clock) {
        g_scaling = false;
        atomic_fetch_add(&g_now, 300);
    }
    ++g_encode_count;
    p->data = force ? k_key_au : k_delta_au;
    p->size = force ? sizeof k_key_au : sizeof k_delta_au;
    if (g_oversize) {
        static uint8_t large[MEDIA_VIDEO_STAGE_BYTES + 1];
        memcpy(large, k_key_au, sizeof k_key_au);
        p->data = large;
        p->size = sizeof large;
    }
    p->encode_us = 100;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_h264_finish(xiaotai_h264_encoder_t *e)
{
    assert((void *)e == &g_device_token);
    ++g_finishes;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_jpeg_open_reserved(const xiaotai_jpeg_config_t *c, size_t cap, xiaotai_jpeg_encoder_t **out)
{
    (void)c;
    (void)cap;
    if (!g_jpeg_available) return XIAOTAI_ERR_NOT_SUPPORTED;
    ++g_jpeg_opens;
    *out = (xiaotai_jpeg_encoder_t *)&g_jpeg_token;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_jpeg_encode(xiaotai_jpeg_encoder_t *e, const xiaotai_camera_frame_t *f, xiaotai_jpeg_packet_t *p)
{
    (void)e;
    (void)f;
    (void)p;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
xiaotai_err_t xiaotai_jpeg_finish(xiaotai_jpeg_encoder_t *e)
{
    assert((void *)e == &g_jpeg_token);
    ++g_jpeg_finishes;
    return XIAOTAI_OK;
}

static xiaotai_frame_result_t accept_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(f && f->format == XIAOTAI_FRAME_H264);
    if (g < 13U) assert(f->key);
    g_last_taken_ts_ms = f->timestamp_ms;
    g_last_key = f->key;
    if (g_oversize) ASSERT_HOST(f->size == MEDIA_VIDEO_STAGE_BYTES + 1 && f->data[f->size - 1] == 0);
    if (g_no_staging) ASSERT_HOST(f->data == k_key_au);
    if (g_timed) atomic_fetch_add(&g_now, 400);
    return XIAOTAI_FRAME_OK;
}

static void poll_one(uint64_t g)
{
    const int64_t end = xiaotai_time_us() + 3000000LL;
    xiaotai_frame_result_t r;
    do {
        ASSERT_HOST(xiaotai_time_us() < end);
        r = xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, accept_sink);
        if (r == XIAOTAI_FRAME_AGAIN) xiaotai_delay_ms(1);
    } while (r == XIAOTAI_FRAME_AGAIN);
    ASSERT_HOST(r == XIAOTAI_FRAME_OK);
}

static void reset_counters(void)
{
    memset(g_open_cfgs, 0, sizeof g_open_cfgs);
    g_open_attempts = 0;
    g_open_succeeds = 0;
    g_finishes = 0;
    g_fail_open_nomem_count = 0;
    g_encode_count = 0;
    g_cap_w = g_cap_h = g_cap_rows = 0;
    g_cap_size = 0;
    g_cap_aligned_16 = false;
    g_enc_close_calls = 0;
    g_enc_close_busy_count = 0;
    g_enc_close_fail_once = false;
    g_jpeg_available = false;
    g_jpeg_opens = 0;
    g_jpeg_finishes = 0;
    g_tracked_scale_ptr = NULL;
    g_tracked_scale_frees = 0;
    atomic_store(&g_fail_bulk_alloc_once, 0);
}

/* Scalar reference in pixel coordinates. Each output chroma cell uses
 * source cell 0 of 2 or cell 1 of 4, including both of its luma rows. */
static void verify_downscale(const uint8_t *src, uint16_t src_w, uint16_t src_h, unsigned scale)
{
    const unsigned dst_w = src_w / scale;
    const unsigned dst_h = src_h / scale;
    const size_t stride = dst_w * 3U / 2U;
    ASSERT_HOST(g_cap_w == dst_w && g_cap_h == dst_h && g_cap_rows == ((dst_h + 15U) & ~15U));
    ASSERT_HOST(g_cap_aligned_16 && g_cap_size == stride * g_cap_rows);
    ASSERT_HOST(g_cap_size <= sizeof g_captured_frame);
    for (unsigned y = 0; y < dst_h; ++y) {
        const unsigned cell = (y / 2) * scale + (scale == 4 ? 1 : 0);
        const unsigned sy = 2 * cell + y % 2;
        const uint8_t *row = g_captured_frame + y * stride;
        for (unsigned x = 0; x < dst_w; ++x) {
            unsigned luma = 0;
            for (unsigned i = 0; i < scale; ++i)
                luma += ref_src_y(src, src_w, x * scale + i, sy);
            ASSERT_HOST(row[3 * (x / 2) + 1 + x % 2] == (luma + scale / 2) / scale);
            if (x % 2) continue;
            unsigned chroma = 0;
            for (unsigned i = 0; i < scale; ++i)
                chroma += ref_src_chroma(src, src_w, (x / 2) * scale + i, sy);
            ASSERT_HOST(row[3 * (x / 2)] == (chroma + scale / 2) / scale);
        }
    }
    for (size_t i = dst_h * stride; i < g_cap_size; ++i)
        ASSERT_HOST(g_captured_frame[i] == (i % 3U ? 16 : 128));
}

/* Distinct U/V ranges and four different pairs per eight rows. Alternate
 * horizontal blocks to expose a wrong triplet boundary as well. */
static void fill_color_blocks(uint8_t *src, unsigned w, unsigned h, bool solid)
{
    for (unsigned y = 0; y < h; ++y) {
        for (unsigned x = 0; x < w; x += 2, src += 3) {
            const unsigned tag = solid ? 0 : (y / 2 % 4) * 16 + ((x / 8 + y / 8) % 2) * 8;
            src[0] = (uint8_t)((y % 2 ? 160 : 32) + tag);
            src[1] = src[2] = (uint8_t)(96 + tag + (solid ? 0 : y % 2));
        }
    }
}

/* Feed the same encoder operations the camera worker uses, without timing
 * the camera thread or depending on the number of frames it queues. */
static void check_row_sampling(uint16_t w, uint16_t h, xiaotai_h264_profile_t profile, unsigned scale)
{
    reset_counters();
    const media_encoder_ops_t *ops = media_encoder_for(XIAOTAI_VIDEO_H264);
    const xiaotai_camera_mode_t mode = {
        .width = w, .height = h, .fps = 15, .format = XIAOTAI_CAMERA_YUV420_PAIRED};
    const xiaotai_camera_desc_t desc = {.row_align = 16};
    media_encoder_t *encoder = NULL;
    ASSERT_HOST(ops && !ops->open(&mode, &desc, profile, &encoder));
    const size_t bytes = (size_t)w * h * 3U / 2U;
    uint8_t *src = malloc(bytes);
    ASSERT_HOST(src);
    xiaotai_camera_frame_t raw = {.data = src, .size = bytes,
        .width = w, .height = h, .rows = h, .format = mode.format, .captured_us = 100000};
    xiaotai_media_frame_t frame;
    /* A truncated block is rejected before the scaler, never rounded up. */
    raw.width -= 2;
    ASSERT_HOST(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    raw.width = w;
    raw.height -= 1;
    ASSERT_HOST(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    raw.height = h;
    --raw.size;
    ASSERT_HOST(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    ++raw.size;
    --raw.rows;
    ASSERT_HOST(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    ++raw.rows;
    ASSERT_HOST(!g_encode_count);
    uint32_t seed = 41;
    for (unsigned pattern = 0; pattern < 6; ++pattern) {
        if (pattern < 2) fill_color_blocks(src, w, h, pattern == 1);
        else if (pattern < 4) memset(src, pattern == 2 ? 0 : 255, bytes);
        else if (pattern == 4) fill_ouyy_evyy_pattern(src, w, h, h);
        else {
            for (size_t i = 0; i < bytes; ++i) {
                seed = seed * 1664525U + 1013904223U;
                src[i] = (uint8_t)(seed >> 24);
            }
        }
#ifdef TEST_ROW_ASAN
        /* Poison every skipped row, including the tail. Reading and then
         * discarding a row would otherwise pass the pixel comparison. */
        const size_t stride = (size_t)w * 3 / 2;
        for (unsigned y = 0; y < h; ++y) {
            if ((y / 2) % scale != (scale == 4 ? 1U : 0U))
                __asan_poison_memory_region(src + y * stride, stride);
        }
#endif
        ASSERT_HOST(!ops->encode(encoder, &raw, true, &frame));
#ifdef TEST_ROW_ASAN
        __asan_unpoison_memory_region(src, bytes);
#endif
        ASSERT_HOST(!ops->release(encoder, &frame));
        verify_downscale(src, w, h, scale);
    }
    ASSERT_HOST(!ops->close(encoder));
    free(src);
}

/* A final unpaired 2x block precludes both scales. The native path
 * requires complete padded input and must leave every byte untouched. */
static void check_native_tail(uint16_t h)
{
    reset_counters();
    const media_encoder_ops_t *ops = media_encoder_for(XIAOTAI_VIDEO_H264);
    const xiaotai_camera_mode_t mode = {640, h, XIAOTAI_CAMERA_YUV420_PAIRED, 15};
    const xiaotai_camera_desc_t desc = {.row_align = 16};
    media_encoder_t *encoder = NULL;
    ASSERT_HOST(ops && !ops->open(&mode, &desc, XIAOTAI_H264_VOIP, &encoder));
    const uint16_t rows = (h + 15U) & ~15U;
    const size_t bytes = (size_t)mode.width * rows * 3 / 2;
    uint8_t *src = aligned_alloc(16, bytes);
    ASSERT_HOST(src && bytes <= sizeof g_captured_frame);
    fill_ouyy_evyy_pattern(src, mode.width, h, rows);
    xiaotai_camera_frame_t raw = {.data = src, .size = bytes - 1, .width = mode.width,
        .height = h, .rows = rows, .format = mode.format, .captured_us = 100000};
    xiaotai_media_frame_t frame;
    ASSERT_HOST(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    ASSERT_HOST(!g_encode_count);
    raw.size = bytes;
    ASSERT_HOST(!ops->encode(encoder, &raw, true, &frame));
    ASSERT_HOST(!ops->release(encoder, &frame));
    ASSERT_HOST(g_cap_w == mode.width && g_cap_h == h && g_cap_rows == rows && g_cap_size == bytes);
    ASSERT_HOST(!memcmp(src, g_captured_frame, bytes));
    ASSERT_HOST(!ops->close(encoder));
    free(src);
}

static void wait_count(atomic_uint *count, unsigned target)
{
    const int64_t deadline = xiaotai_time_us() + 3000000;
    while (atomic_load(count) < target) {
        ASSERT_HOST(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
}

static xiaotai_frame_result_t slow_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    ASSERT_HOST(f->key && f->size == sizeof k_key_au && f->data != k_key_au);
    /* The next encode may finish, but must not overwrite this pinned copy. */
    wait_count(&g_released, 2);
    ASSERT_HOST(!memcmp(f->data, k_key_au, f->size) && f->timestamp_ms == 100U);
    return XIAOTAI_FRAME_FAILED;
}

static void start_script(uint64_t g, const int64_t *stamps, size_t count)
{
    reset_counters();
    atomic_store(&g_released, 0);
    g_custom_stamps_us = stamps;
    g_custom_stamps_count = count;
    g_custom_stamps_idx = 0;
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    ASSERT_HOST(!xiaotai_media_prepare_profile(g, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP));
    ASSERT_HOST(!xiaotai_media_start(g));
}

static xiaotai_signal_t g_entered, g_resume;

static xiaotai_frame_result_t pinned_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    ASSERT_HOST(f->data != k_key_au && f->size == sizeof k_key_au);
    xiaotai_signal_give(&g_entered);
    ASSERT_HOST(xiaotai_signal_take(&g_resume, 3000));
    ASSERT_HOST(!memcmp(f->data, k_key_au, sizeof k_key_au));
    return XIAOTAI_FRAME_OK;
}

static void *take_pinned(void *arg)
{
    uint64_t g = *(uint64_t *)arg;
    ASSERT_HOST(xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, pinned_sink) == XIAOTAI_FRAME_OK);
    return NULL;
}

static void *stop_pinned(void *arg)
{
    ASSERT_HOST(!xiaotai_media_stop(*(uint64_t *)arg, 0));
    return NULL;
}

static void test_stop_pinned(void)
{
    uint64_t g = 36;
    const int64_t stamps[] = {100000, 166667};
    pthread_t consumer, stopper;
    ASSERT_HOST(!xiaotai_signal_init(&g_entered) && !xiaotai_signal_init(&g_resume));
    g_external = true;
    start_script(g, stamps, 2);
    wait_count(&g_released, 2);
    ASSERT_HOST(!pthread_create(&consumer, NULL, take_pinned, &g));
    ASSERT_HOST(xiaotai_signal_take(&g_entered, 3000));
    ASSERT_HOST(!pthread_create(&stopper, NULL, stop_pinned, &g));
    const int64_t deadline = xiaotai_time_us() + 3000000;
    xiaotai_media_diagnostics_t diag;
    while (xiaotai_media_get_diagnostics(g, &diag) != XIAOTAI_MEDIA_STATE)
        ASSERT_HOST(xiaotai_time_us() < deadline);
    xiaotai_signal_give(&g_resume);
    ASSERT_HOST(!pthread_join(consumer, NULL) && !pthread_join(stopper, NULL));
    ASSERT_HOST(g_finishes == 1 && g_borrowed == g_returned);
    xiaotai_signal_deinit(&g_resume);
    xiaotai_signal_deinit(&g_entered);
    g_external = false;
    g_custom_stamps_us = NULL;
}

static void test_slow_consumer(void)
{
    const int64_t stamps[] = {100000, 166667, 233334};
    g_external = true;
    start_script(27, stamps, 3);
    wait_count(&g_released, 1);
    const int64_t deadline = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t result;
    do {
        ASSERT_HOST(xiaotai_time_us() < deadline);
        result = xiaotai_media_take(27, XIAOTAI_FRAME_VIDEO, slow_sink);
    } while (result == XIAOTAI_FRAME_AGAIN);
    ASSERT_HOST(result == XIAOTAI_FRAME_FAILED);
    poll_one(27);
    ASSERT_HOST(g_last_taken_ts_ms == 233 && g_last_key);
    ASSERT_HOST(!xiaotai_media_stop(27, 0) && g_borrowed == g_returned);

    /* Both the unpublished next frame and the waiting copy drain on OFF. */
    start_script(28, stamps, 3);
    wait_count(&g_released, 2);
    ASSERT_HOST(!xiaotai_media_set_inputs(28, false, XIAOTAI_MEDIA_CAMERA_OFF));
    ASSERT_HOST(g_encode_count == 2 && g_borrowed == g_returned);
    ASSERT_HOST(!xiaotai_media_stop(28, 0));
    g_external = false;
    start_script(29, stamps, 3);
    wait_count(&g_released, 1);
    ASSERT_HOST(!xiaotai_media_stop(29, 0));
    ASSERT_HOST(g_encode_count == 1 && g_borrowed == g_returned);
    g_external = true;
    g_no_staging = true;
    start_script(30, stamps, 1);
    poll_one(30);
    ASSERT_HOST(!xiaotai_media_stop(30, 0));
    g_no_staging = false;
    g_oversize = true;
    start_script(31, stamps, 1);
    poll_one(31);
    ASSERT_HOST(!xiaotai_media_stop(31, 0) && g_borrowed == g_returned);
    g_oversize = g_external = false;
    g_custom_stamps_us = NULL;
}

/* After two empty polls the worker has completed a stats update at 'now'. */
static void advance_clock(int64_t now)
{
    atomic_store(&g_now, now);
    wait_count(&g_polls, atomic_load(&g_polls) + 2);
}

static void test_uplink_stats(void)
{
    ASSERT_HOST(!unsetenv("XIAOTAI_HOST_LOG_QUIET"));
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    ASSERT_HOST(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    const int64_t stamps[] = {100000, 110000};
    g_timed = true;
    atomic_store(&g_now, 0);
    start_script(32, stamps, 2);
    poll_one(32);
    wait_count(&g_released, 2);
    advance_clock(1999999);
    ASSERT_HOST(!fflush(stderr));
    long before = ftell(log);
    advance_clock(2000000);
    ASSERT_HOST(!fflush(stderr));
    long boundary = ftell(log);
    advance_clock(4000000);
    ASSERT_HOST(!fflush(stderr));
    long idle = ftell(log);
    atomic_store(&g_extra_skip, true);
    wait_count(&g_released, 3);
    advance_clock(6000000);
    ASSERT_HOST(!xiaotai_media_stop(32, 0));
    atomic_store(&g_now, 4000000);

    start_script(33, stamps, 2);
    poll_one(33);
    wait_count(&g_released, 2);
    advance_clock(4900000);
    advance_clock(4500000); /* rollback within the same window */
    advance_clock(6500000);
    ASSERT_HOST(!xiaotai_media_stop(33, 0));
    start_script(34, stamps, 2);
    poll_one(34);
    wait_count(&g_released, 2);
    ASSERT_HOST(!xiaotai_media_stop(34, 0));
    start_script(35, stamps, 0);
    advance_clock(9000000);
    ASSERT_HOST(!xiaotai_media_stop(35, 0));
    g_timed = false;
    g_custom_stamps_us = NULL;
    ASSERT_HOST(!fflush(stderr) && dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    rewind(log);
    char line[512];
    unsigned lines = 0;
    while (fgets(line, sizeof line, log)) {
        if (!strstr(line, "uplink_enc:")) continue;
        ++lines;
        if (lines == 2) {
            ASSERT_HOST(strstr(line, "(media_video) uplink_enc: enc_fps=0.0 pacing_skip=1 "
                                     "acq_avg_us=0 scale_avg_us=0 enc_avg_us=0 pub_wait_avg_us=0 frames=0"));
            continue;
        }
        ASSERT_HOST(strstr(line, "(media_video) uplink_enc: enc_fps=0.5 pacing_skip=1 "
                                 "acq_avg_us=100 scale_avg_us=10 enc_avg_us=320 pub_wait_avg_us=400 frames=1"));
    }
    fclose(log);
    ASSERT_HOST(lines == 2 && before == 0 && boundary > before && idle == boundary);
}

int main(void)
{
    assert(xiaotai_hal_init() == XIAOTAI_OK);
    check_row_sampling(1280, 960, XIAOTAI_H264_VOIP, 4);
    check_row_sampling(1280, 720, XIAOTAI_H264_VOIP, 4);
    check_row_sampling(960, 720, XIAOTAI_H264_VOIP, 4);
    check_row_sampling(1024, 712, XIAOTAI_H264_VOIP, 4);
    check_row_sampling(1280, 960, XIAOTAI_H264_LIVE, 2);
    check_row_sampling(1280, 720, XIAOTAI_H264_LIVE, 2);
    check_row_sampling(672, 484, XIAOTAI_H264_LIVE, 2);
    check_row_sampling(640, 480, XIAOTAI_H264_VOIP, 2);
    /* VOIP cannot use 4x on partial blocks. Only remainder 4 permits 2x. */
    check_native_tail(322);
    check_row_sampling(1280, 724, XIAOTAI_H264_VOIP, 2);
    check_native_tail(326);
    /* Width/height outside the 2x grid must not round into a valid scaled mode. */
    const media_encoder_ops_t *ops = media_encoder_for(XIAOTAI_VIDEO_H264);
    const xiaotai_camera_desc_t desc = {.row_align = 16};
    xiaotai_camera_mode_t edge = {1278, 720, XIAOTAI_CAMERA_YUV420_PAIRED, 15};
    ASSERT_HOST(ops->query(&edge, &desc) == XIAOTAI_ERR_NOT_SUPPORTED);
    edge.width = 1280;
    edge.height = 719;
    ASSERT_HOST(ops->query(&edge, &desc) == XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};

    /* 1. 1280x960 O_UYY_E_VYY LIVE -> automatic 2x downscale to 640x480 with 2.1 RC params. */
    reset_counters();
    g_src_w = 1280;
    g_src_h = 960;
    g_src_rows = 960;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    g_cam_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV420_PAIRED,
        .max_width = 1280,
        .max_height = 960,
        .row_align = 16,
        .max_fps = 45,
    };
    xiaotai_media_video_capabilities_t vcaps = {0};
    assert(xiaotai_media_get_video_capabilities(&vcaps) == XIAOTAI_MEDIA_OK);
    assert(vcaps.up_mask == (1U << XIAOTAI_VIDEO_H264) && vcaps.up_width == 1280U && vcaps.up_height == 960U);
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_H264);
    assert(xiaotai_media_prepare(1, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_open_attempts == 1U && g_open_succeeds == 1U);
    assert(g_open_cfgs[0].width == 640U && g_open_cfgs[0].height == 480U && g_open_cfgs[0].rows == 480U);
    assert(g_open_cfgs[0].fps == 20U && g_open_cfgs[0].bitrate_bps == 800000U);
    assert(g_open_cfgs[0].min_qp == 30U && g_open_cfgs[0].max_qp == 45U && g_open_cfgs[0].key_interval == 30U);
    assert(xiaotai_media_start(1) == XIAOTAI_MEDIA_OK);
    poll_one(1);
    assert(xiaotai_media_stop(1, 0) == XIAOTAI_MEDIA_OK);
    assert(g_encode_count >= 1U && g_finishes == 1U && g_cam_opens == g_cam_closes);
    verify_downscale(g_src_frame, 1280, 960, 2);

    /* 2. 1280x960 LIVE when 640x480 hits NO_MEM -> automatic 4x downscale fallback to 320x240. */
    reset_counters();
    g_fail_open_nomem_count = 1;
    assert(xiaotai_media_prepare(2, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_open_attempts == 2U && g_open_succeeds == 1U);
    assert(g_open_cfgs[0].width == 640U && g_open_cfgs[0].height == 480U);
    assert(g_open_cfgs[1].width == 320U && g_open_cfgs[1].height == 240U && g_open_cfgs[1].rows == 240U);
    assert(g_open_cfgs[1].bitrate_bps == 200000U && g_open_cfgs[1].min_qp == 30U && g_open_cfgs[1].max_qp == 46U &&
           g_open_cfgs[1].key_interval == 30U);
    assert(xiaotai_media_start(2) == XIAOTAI_MEDIA_OK);
    poll_one(2);
    assert(xiaotai_media_stop(2, 0) == XIAOTAI_MEDIA_OK);
    assert(g_encode_count >= 1U && g_finishes == 1U);
    verify_downscale(g_src_frame, 1280, 960, 4);

    /* 3. 640x480 LIVE when 640x480 hits NO_MEM -> automatic 2x downscale fallback to 320x240. */
    reset_counters();
    g_src_w = 640;
    g_src_h = 480;
    g_src_rows = 480;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    g_cam_desc.max_width = 640;
    g_cam_desc.max_height = 480;
    g_cam_desc.max_fps = 15;
    g_fail_open_nomem_count = 1;
    assert(xiaotai_media_prepare(3, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_open_attempts == 2U && g_open_succeeds == 1U);
    assert(g_open_cfgs[0].width == 640U && g_open_cfgs[0].height == 480U && g_open_cfgs[0].fps == 15U);
    assert(g_open_cfgs[1].width == 320U && g_open_cfgs[1].height == 240U && g_open_cfgs[1].rows == 240U);
    assert(g_open_cfgs[1].bitrate_bps == 200000U && g_open_cfgs[1].min_qp == 30U && g_open_cfgs[1].max_qp == 46U &&
           g_open_cfgs[1].key_interval == 30U);
    assert(xiaotai_media_start(3) == XIAOTAI_MEDIA_OK);
    poll_one(3);
    assert(xiaotai_media_stop(3, 0) == XIAOTAI_MEDIA_OK);
    assert(g_encode_count >= 1U && g_finishes == 1U);
    verify_downscale(g_src_frame, 640, 480, 2);

    /* 4. Rollback on double NO_MEM (both 640x480 and 320x240 fail) -> clean NO_MEMORY, 0 leaks. */
    reset_counters();
    g_src_w = 1280;
    g_src_h = 960;
    g_src_rows = 960;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    g_cam_desc.max_width = 1280;
    g_cam_desc.max_height = 960;
    g_fail_open_nomem_count = 2;
    assert(xiaotai_media_prepare(4, &cfg) == XIAOTAI_MEDIA_NO_MEMORY);
    assert(g_open_attempts == 2U && g_open_succeeds == 0U && g_finishes == 0U);

    /* 5. Rollback when BULK downscale buffer allocation fails after encoder open succeeds. */
    reset_counters();
    atomic_store(&g_fail_bulk_alloc_once, 1);
    /* xiaotai_media_prepare uses xiaotai_mem_calloc for media_session_t (not alloc),
     * so the very first xiaotai_mem_alloc(BULK) is the encoder downscale buffer. */
    assert(xiaotai_media_prepare(5, &cfg) == XIAOTAI_MEDIA_NO_MEMORY);
    assert(g_open_succeeds == 1U && g_finishes == 1U);

    /* 6. Native 640x480 LIVE (no NO_MEM) -> zero downscale, 800 kbps / qp 30..45 / gop 30. */
    reset_counters();
    g_src_w = 640;
    g_src_h = 480;
    g_src_rows = 480;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    g_cam_desc.max_width = 640;
    g_cam_desc.max_height = 480;
    assert(xiaotai_media_prepare(6, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_open_attempts == 1U && g_open_cfgs[0].width == 640U && g_open_cfgs[0].height == 480U);
    assert(g_open_cfgs[0].bitrate_bps == 800000U && g_open_cfgs[0].min_qp == 30U && g_open_cfgs[0].max_qp == 45U &&
           g_open_cfgs[0].key_interval == 30U);
    assert(xiaotai_media_stop(6, 0) == XIAOTAI_MEDIA_OK);
    assert(g_finishes == 1U);

    /* 7. XIAOTAI_H264_SELF_TEST on 320x238 retains 2 Mbps / 30 fps / qp 20..40 without regression. */
    reset_counters();
    g_src_w = 320;
    g_src_h = 238;
    g_src_rows = 240;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    g_cam_desc.max_width = 320;
    g_cam_desc.max_height = 238;
    g_cam_desc.max_fps = 0;
    assert(xiaotai_media_prepare_profile(7, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_SELF_TEST) ==
           XIAOTAI_MEDIA_OK);
    assert(g_open_attempts == 1U && g_open_cfgs[0].width == 320U && g_open_cfgs[0].height == 238U &&
           g_open_cfgs[0].rows == 240U);
    assert(g_open_cfgs[0].fps == 30U && g_open_cfgs[0].bitrate_bps == 2000000U && g_open_cfgs[0].min_qp == 20U &&
           g_open_cfgs[0].max_qp == 40U && g_open_cfgs[0].key_interval == 30U);
    assert(xiaotai_media_stop(7, 0) == XIAOTAI_MEDIA_OK);
    assert(g_finishes == 1U);

    /* 8. XIAOTAI_H264_VOIP on 1280x960@45fps -> direct 4x downscale to 320x240@15fps, 200 kbps. */
    reset_counters();
    g_src_w = 1280;
    g_src_h = 960;
    g_src_rows = 960;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    g_cam_desc.max_width = 1280;
    g_cam_desc.max_height = 960;
    g_cam_desc.max_fps = 45;
    assert(xiaotai_media_prepare_profile(8, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) == XIAOTAI_MEDIA_OK);
    assert(g_open_attempts == 1U && g_open_succeeds == 1U);
    assert(g_open_cfgs[0].width == 320U && g_open_cfgs[0].height == 240U && g_open_cfgs[0].rows == 240U);
    assert(g_open_cfgs[0].fps == 15U && g_open_cfgs[0].bitrate_bps == 200000U);
    assert(g_open_cfgs[0].min_qp == 30U && g_open_cfgs[0].max_qp == 46U && g_open_cfgs[0].key_interval == 30U);
    assert(xiaotai_media_start(8) == XIAOTAI_MEDIA_OK);
    poll_one(8);
    assert(xiaotai_media_stop(8, 0) == XIAOTAI_MEDIA_OK);
    assert(g_encode_count >= 1U && g_finishes == 1U);
    verify_downscale(g_src_frame, 1280, 960, 4);

    /* 9. XIAOTAI_H264_VOIP on 640x480@30fps -> direct 2x downscale to 320x240@15fps, 200 kbps. */
    reset_counters();
    g_src_w = 640;
    g_src_h = 480;
    g_src_rows = 480;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    g_cam_desc.max_width = 640;
    g_cam_desc.max_height = 480;
    g_cam_desc.max_fps = 30;
    assert(xiaotai_media_prepare_profile(9, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) == XIAOTAI_MEDIA_OK);
    assert(g_open_attempts == 1U && g_open_succeeds == 1U);
    assert(g_open_cfgs[0].width == 320U && g_open_cfgs[0].height == 240U && g_open_cfgs[0].rows == 240U);
    assert(g_open_cfgs[0].fps == 15U && g_open_cfgs[0].bitrate_bps == 200000U);
    assert(xiaotai_media_start(9) == XIAOTAI_MEDIA_OK);
    poll_one(9);
    assert(xiaotai_media_stop(9, 0) == XIAOTAI_MEDIA_OK);
    assert(g_encode_count >= 1U && g_finishes == 1U);
    verify_downscale(g_src_frame, 640, 480, 2);

    /* 10. XIAOTAI_H264_VOIP on 320x240@10fps -> native 1x, preserves lower 10fps, 200 kbps. */
    reset_counters();
    g_src_w = 320;
    g_src_h = 240;
    g_src_rows = 240;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    g_cam_desc.max_width = 320;
    g_cam_desc.max_height = 240;
    g_cam_desc.max_fps = 10;
    assert(xiaotai_media_prepare_profile(10, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) == XIAOTAI_MEDIA_OK);
    assert(g_open_attempts == 1U && g_open_cfgs[0].width == 320U && g_open_cfgs[0].height == 240U);
    assert(g_open_cfgs[0].fps == 10U && g_open_cfgs[0].bitrate_bps == 200000U);
    assert(xiaotai_media_stop(10, 0) == XIAOTAI_MEDIA_OK);

    /* 11. Invalid H.264 profile (> XIAOTAI_H264_VOIP) and non-H264 with VOIP profile are rejected. */
    assert(xiaotai_media_prepare_profile(11, &cfg, XIAOTAI_PLAYBACK_DEFAULT,
                                         (xiaotai_h264_profile_t)(XIAOTAI_H264_VOIP + 1)) == XIAOTAI_MEDIA_INVALID);
    const xiaotai_media_config_t audio_only = {.decode_audio = true};
    assert(xiaotai_media_prepare_profile(12, &audio_only, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) ==
           XIAOTAI_MEDIA_INVALID);

    /* 12. XIAOTAI_H264_VOIP 62000 us throttle boundary: 61999 us dropped, 62000 us admitted. */
    reset_counters();
    g_src_w = 320;
    g_src_h = 240;
    g_src_rows = 240;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    g_cam_desc.max_width = 320;
    g_cam_desc.max_height = 240;
    g_cam_desc.max_fps = 30;
    static const int64_t k_voip_stamps[] = {100000LL, 161999LL, 162000LL};
    g_custom_stamps_us = k_voip_stamps;
    g_custom_stamps_count = sizeof(k_voip_stamps) / sizeof(k_voip_stamps[0]);
    g_custom_stamps_idx = 0U;
    assert(xiaotai_media_prepare_profile(13, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(13) == XIAOTAI_MEDIA_OK);
    poll_one(13);
    assert(g_last_taken_ts_ms == 100U);
    poll_one(13);
    assert(g_last_taken_ts_ms == 162U);
    assert(xiaotai_media_stop(13, 0) == XIAOTAI_MEDIA_OK);
    g_custom_stamps_us = NULL;
    g_custom_stamps_count = 0U;
    assert(g_custom_stamps_idx == 3U && g_borrowed == g_returned && g_encode_count == 2U);

    /* Compare with XIAOTAI_H264_LIVE 50000 us throttle boundary: 49999 us dropped, 50000 us admitted. */
    reset_counters();
    static const int64_t k_live_stamps[] = {100000LL, 149999LL, 150000LL};
    g_custom_stamps_us = k_live_stamps;
    g_custom_stamps_count = sizeof(k_live_stamps) / sizeof(k_live_stamps[0]);
    g_custom_stamps_idx = 0U;
    assert(xiaotai_media_prepare_profile(14, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(14) == XIAOTAI_MEDIA_OK);
    poll_one(14);
    assert(g_last_taken_ts_ms == 100U);
    poll_one(14);
    assert(g_last_taken_ts_ms == 150U);
    assert(xiaotai_media_stop(14, 0) == XIAOTAI_MEDIA_OK);
    g_custom_stamps_us = NULL;
    g_custom_stamps_count = 0U;
    assert(g_custom_stamps_idx == 3U && g_borrowed == g_returned && g_encode_count == 2U);

    /* 13. Pending-close retry on XIAOTAI_ERR_BUSY (same codec): must not leak handle or scale_alloc. */
    reset_counters();
    g_src_w = 1280;
    g_src_h = 960;
    g_src_rows = 960;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    g_cam_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV420_PAIRED,
        .max_width = 1280,
        .max_height = 960,
        .row_align = 16,
        .max_fps = 30,
    };
    assert(xiaotai_media_prepare(15, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_tracked_scale_ptr != NULL && g_tracked_scale_frees == 0U);
    g_enc_close_busy_count = 2;
    assert(xiaotai_media_stop(15, 0) == XIAOTAI_MEDIA_IO);
    assert(g_enc_close_calls == 1U && g_finishes == 0U && g_tracked_scale_ptr != NULL && g_tracked_scale_frees == 0U);

    /* While HAL close is still BUSY, next prepare retries close and returns BUSY without calling open. */
    assert(xiaotai_media_prepare(16, &cfg) == XIAOTAI_MEDIA_BUSY);
    assert(g_enc_close_calls == 2U && g_open_attempts == 1U && g_finishes == 0U && g_tracked_scale_ptr != NULL);

    /* Once BUSY clears, next prepare closes pending handle, frees old scale_alloc, then opens cleanly. */
    assert(xiaotai_media_prepare(17, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_enc_close_calls == 3U && g_finishes == 1U && g_tracked_scale_frees == 1U && g_open_attempts == 2U);
    assert(g_tracked_scale_ptr != NULL);
    assert(xiaotai_media_start(17) == XIAOTAI_MEDIA_OK);
    poll_one(17);
    assert(xiaotai_media_stop(17, 0) == XIAOTAI_MEDIA_OK);
    assert(g_finishes == 2U && g_tracked_scale_frees == 2U && g_tracked_scale_ptr == NULL);

    /* 14. Cross-codec switch after BUSY close (H.264 -> MJPEG): must never overwrite pending H.264 slot. */
    reset_counters();
    assert(xiaotai_media_prepare(18, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_tracked_scale_ptr != NULL);
    g_enc_close_busy_count = 2;
    assert(xiaotai_media_stop(18, 0) == XIAOTAI_MEDIA_IO);
    assert(g_finishes == 0U && g_tracked_scale_ptr != NULL);

    g_jpeg_available = true;
    g_cam_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV422, .max_width = 320, .max_height = 240, .row_align = 1, .max_fps = 15,
    };
    const xiaotai_media_config_t mjpeg_cfg = {.video = XIAOTAI_VIDEO_MJPEG};
    assert(xiaotai_media_prepare(19, &mjpeg_cfg) == XIAOTAI_MEDIA_BUSY);
    assert(g_jpeg_opens == 0U && g_finishes == 0U && g_tracked_scale_ptr != NULL);
    assert(xiaotai_media_prepare(20, &mjpeg_cfg) == XIAOTAI_MEDIA_OK);
    assert(g_finishes == 1U && g_tracked_scale_frees == 1U && g_tracked_scale_ptr == NULL && g_jpeg_opens == 1U);
    assert(xiaotai_media_stop(20, 0) == XIAOTAI_MEDIA_OK);
    assert(g_jpeg_finishes == 1U);

    /* 15. Pending close retry returning non-BUSY error clears slot, frees scale_alloc, reports IO, then recovers. */
    reset_counters();
    g_cam_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV420_PAIRED,
        .max_width = 1280,
        .max_height = 960,
        .row_align = 16,
        .max_fps = 30,
    };
    assert(xiaotai_media_prepare(21, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_tracked_scale_ptr != NULL);
    g_enc_close_busy_count = 1;
    assert(xiaotai_media_stop(21, 0) == XIAOTAI_MEDIA_IO);
    assert(g_finishes == 0U && g_tracked_scale_ptr != NULL);
    g_enc_close_fail_once = true;
    assert(xiaotai_media_prepare(22, &cfg) == XIAOTAI_MEDIA_IO);
    assert(g_finishes == 1U && g_tracked_scale_frees == 1U && g_tracked_scale_ptr == NULL && g_open_attempts == 1U);
    assert(xiaotai_media_prepare(23, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_stop(23, 0) == XIAOTAI_MEDIA_OK);
    assert(g_finishes == 2U && g_tracked_scale_frees == 2U && g_tracked_scale_ptr == NULL);

    /* 16. Rollback close returning BUSY after scale_alloc OOM is tracked and retried on next prepare. */
    reset_counters();
    atomic_store(&g_fail_bulk_alloc_once, 1);
    g_enc_close_busy_count = 1;
    assert(xiaotai_media_prepare(24, &cfg) == XIAOTAI_MEDIA_NO_MEMORY);
    assert(g_open_succeeds == 1U && g_finishes == 0U && g_enc_close_calls == 1U);
    assert(xiaotai_media_prepare(25, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_finishes == 1U && g_open_succeeds == 2U && g_tracked_scale_ptr != NULL);
    assert(xiaotai_media_stop(25, 0) == XIAOTAI_MEDIA_OK);
    assert(g_finishes == 2U && g_tracked_scale_frees == 1U && g_tracked_scale_ptr == NULL);

    /* Three capture ticks with jitter. Two ticks or repeated early frames
     * must not buy a sustained rate above the negotiated ceiling. */
    g_cam_desc.max_fps = 45;
    static const int64_t jitter[] = {100000, 144444, 161500, 188889, 222999, 233333, 255555, 300000};
    start_script(26, jitter, sizeof jitter / sizeof *jitter);
    const uint32_t expected[] = {100, 161, 233, 300};
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        poll_one(26);
        ASSERT_HOST(g_last_taken_ts_ms == expected[i]);
    }
    ASSERT_HOST(!xiaotai_media_stop(26, 0));
    ASSERT_HOST(g_encode_count == 4 && g_borrowed == g_returned);
    g_custom_stamps_us = NULL;

    test_slow_consumer();
    test_uplink_stats();
    test_stop_pinned();
    printf("core_media_h264_downscale: PASS\n");
    return 0;
}
