// SPDX-License-Identifier: MIT
/* Issue #160 regression tests for portable O_UYY_E_VYY H.264 downscaling,
 * NO_MEM fallback (1280x960 -> 1280x720 -> 640x480 -> 320x240, 640x480 -> 320x240),
 * 16-byte BULK alignment, rollback on allocation/open failure, and live
 * rate-control parameters while preserving SELF_TEST behavior. */
#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <unistd.h>
#include "encoder_internal.h"
#include "video_test_check.h"
#include "../src/encoder.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_video_decoder.h"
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
static atomic_int g_fail_bulk_alloc_once;
static atomic_uint g_bulk_alloc_calls;
enum { STAGE_LIMIT = 64 * 1024, VOIP_LIMIT = 16 * 1024 };
static bool g_no_staging;
static size_t g_idr_size, g_stage_limit = VOIP_LIMIT;
static uint8_t g_idr[STAGE_LIMIT + 1];
static _Atomic(void *) g_stage;
static atomic_uint g_stage_attempts;

void __real_xiaotai_mem_free(void *ptr);
void __wrap_xiaotai_mem_free(void *ptr)
{
    if (ptr && ptr == atomic_load(&g_stage)) atomic_store(&g_stage, NULL);
    __real_xiaotai_mem_free(ptr);
}

void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (kind == XIAOTAI_MEM_BULK) {
        if (size == g_stage_limit) {
            ++g_stage_attempts;
            CHECK(!atomic_load(&g_stage));
            if (g_no_staging) return NULL;
            void *ptr = __real_xiaotai_mem_alloc(kind, size);
            atomic_store(&g_stage, ptr);
            return ptr;
        }
        atomic_fetch_add(&g_bulk_alloc_calls, 1U);
        int left = atomic_load(&g_fail_bulk_alloc_once);
        while (left > 0) {
            if (atomic_compare_exchange_weak(&g_fail_bulk_alloc_once, &left, left - 1)) {
                return NULL;
            }
        }
    }
    return __real_xiaotai_mem_alloc(kind, size);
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
static atomic_uint g_released, g_polls, g_encode_count;
static bool g_crop_loan;
static int g_decoder;
static bool g_decoder_unsupported;
static unsigned g_decoder_attempts;

/* Keep a real downlink configured through prepare instead of silently
 * degrading to uplink only when the host lacks a decoder. */
xiaotai_err_t __wrap_xiaotai_hal_video_decoder_query(xiaotai_codec_t codec, xiaotai_hal_video_decoder_caps_t *caps)
{
    CHECK(codec == XIAOTAI_CODEC_JPEG);
    *caps = (xiaotai_hal_video_decoder_caps_t){.max_width = 320, .max_height = 240, .max_pixels = 320 * 240,
                                              .output_pixels = 1U << XIAOTAI_PIXEL_RGB565};
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_hal_video_decoder_open(const xiaotai_hal_video_decoder_config_t *cfg,
                                                     xiaotai_hal_video_decoder_t **out)
{
    CHECK(cfg->codec == XIAOTAI_CODEC_JPEG && !g_decoder);
    ++g_decoder_attempts;
    if (g_decoder_unsupported) return XIAOTAI_ERR_NOT_SUPPORTED;
    g_decoder = 1;
    *out = (xiaotai_hal_video_decoder_t *)&g_decoder;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_hal_video_decoder_close(xiaotai_hal_video_decoder_t *decoder)
{
    CHECK((void *)decoder == &g_decoder && g_decoder);
    g_decoder = 0;
    return XIAOTAI_OK;
}

xiaotai_err_t __real_xiaotai_hal_video_encoder_release(xiaotai_hal_video_encoder_t *, xiaotai_hal_video_packet_t *);
xiaotai_err_t __wrap_xiaotai_hal_video_encoder_release(xiaotai_hal_video_encoder_t *e, xiaotai_hal_video_packet_t *p)
{
    xiaotai_err_t err = __real_xiaotai_hal_video_encoder_release(e, p);
    if (!err) g_crop_loan = false;
    return err;
}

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
    CHECK(!g_crop_loan && frame->data == g_src_frame && g_borrowed == g_returned + 1U);
    CHECK(frame->width == g_src_w && frame->height == g_src_h && frame->rows == g_src_rows &&
          frame->size == g_src_frame_bytes && frame->format == XIAOTAI_CAMERA_YUV420_PAIRED);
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

static xiaotai_err_t speaker_ok(void *p) { (void)p; return XIAOTAI_OK; }
static xiaotai_err_t speaker_volume(void *p, uint8_t v) { (void)p; (void)v; return XIAOTAI_OK; }
static xiaotai_err_t speaker_write(void *p, void *data, size_t n)
{
    (void)p;
    (void)data;
    (void)n;
    xiaotai_delay_ms(5);
    return XIAOTAI_OK;
}

static const xiaotai_audio_output_t *speaker(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t out = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 160, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = speaker_ok, .close = speaker_ok, .write = speaker_write, .set_volume = speaker_volume,
    };
    return i ? NULL : &out;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t ops = {.camera = board_camera, .audio_output = speaker};
    return &ops;
}

/* ---- Fake H.264 encoder capturing open configs and encoded frames ---- */
static xiaotai_h264_config_t g_open_cfgs[4];
static unsigned g_open_attempts;
static unsigned g_open_succeeds;
static unsigned g_finishes;
static int g_fail_open_nomem_count;
static int g_device_token;

static uint8_t g_captured_frame[640U * 480U * 3U / 2U];
static uint16_t g_cap_w, g_cap_h, g_cap_rows;
static size_t g_cap_size;
static bool g_cap_aligned_16;
static xiaotai_err_t g_open_error;

bool xiaotai_h264_available(void) { return true; }
bool xiaotai_jpeg_available(void) { return false; }

xiaotai_err_t xiaotai_h264_open(const xiaotai_h264_config_t *c, xiaotai_h264_encoder_t **out)
{
    assert(c && out);
    if (g_open_attempts < 4U) g_open_cfgs[g_open_attempts] = *c;
    ++g_open_attempts;
    if (g_fail_open_nomem_count > 0) {
        --g_fail_open_nomem_count;
        return XIAOTAI_ERR_NO_MEM;
    }
    if (g_open_error) return g_open_error;
    CHECK(g_open_succeeds == g_finishes);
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
    const xiaotai_h264_config_t *cfg = &g_open_cfgs[g_open_attempts - 1];
    CHECK(f->width == cfg->width && f->height == cfg->height && f->rows == cfg->rows);
    if (f->width == 1280 && f->height == 720) {
        CHECK(f->data == g_src_frame + 230400 && f->size == 1382400 && f->rows == 720);
        g_crop_loan = true;
    }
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
    if (g_idr_size && force) {
        p->data = g_idr;
        p->size = g_idr_size;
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
    (void)out;
    return XIAOTAI_ERR_NOT_SUPPORTED;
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
    (void)e;
    return XIAOTAI_OK;
}

static void wait_count(atomic_uint *count, unsigned target)
{
    const int64_t deadline = xiaotai_time_us() + 3000000;
    while (atomic_load(count) < target) {
        CHECK(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
}

static xiaotai_frame_result_t accept_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(f && f->format == XIAOTAI_FRAME_H264);
    if (g < 13U) assert(f->key);
    g_last_taken_ts_ms = f->timestamp_ms;
    g_last_key = f->key;
    if (g_idr_size) {
        CHECK(f->key && f->size == g_idr_size);
        if (g_external && !g_no_staging && g_idr_size <= g_stage_limit) {
            CHECK(f->data != g_idr && f->data == atomic_load(&g_stage));
            /* The next encode must finish while this packet is pinned. */
            CHECK(atomic_load(&g_released) >= 1);
            wait_count(&g_encode_count, 2);
        } else {
            CHECK(f->data == g_idr && atomic_load(&g_encode_count) == 1);
            CHECK(atomic_load(&g_released) == (unsigned)(g_open_cfgs[0].width != 1280));
        }
        CHECK(!memcmp(f->data, g_idr, f->size));
    }
    if (g_timed) atomic_fetch_add(&g_now, 400);
    return XIAOTAI_FRAME_OK;
}

static void poll_one(uint64_t g)
{
    const int64_t end = xiaotai_time_us() + 3000000LL;
    xiaotai_frame_result_t r;
    do {
        CHECK(xiaotai_time_us() < end);
        r = xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, accept_sink);
        if (r == XIAOTAI_FRAME_AGAIN) xiaotai_delay_ms(1);
    } while (r == XIAOTAI_FRAME_AGAIN);
    CHECK(r == XIAOTAI_FRAME_OK);
}

static void reset_counters(void)
{
    memset(g_open_cfgs, 0, sizeof g_open_cfgs);
    g_decoder_attempts = 0;
    g_decoder_unsupported = false;
    g_open_attempts = 0;
    g_open_succeeds = 0;
    g_finishes = 0;
    g_fail_open_nomem_count = 0;
    g_open_error = XIAOTAI_OK;
    g_bulk_alloc_calls = 0;
    g_encode_count = 0;
    g_cap_w = g_cap_h = g_cap_rows = 0;
    g_cap_size = 0;
    g_cap_aligned_16 = false;
    atomic_store(&g_fail_bulk_alloc_once, 0);
}

/* Scalar reference in pixel coordinates. Each output chroma cell uses
 * source cell 0 of 2 or cell 1 of 4, including both of its luma rows. */
static void verify_downscale(const uint8_t *src, uint16_t src_w, uint16_t src_h, unsigned scale)
{
    const unsigned dst_w = src_w / scale;
    const unsigned dst_h = src_h / scale;
    const size_t stride = dst_w * 3U / 2U;
    assert(g_cap_w == dst_w && g_cap_h == dst_h && g_cap_rows == ((dst_h + 15U) & ~15U));
    assert(g_cap_aligned_16 && g_cap_size == stride * g_cap_rows);
    assert(g_cap_size <= sizeof g_captured_frame);
    for (unsigned y = 0; y < dst_h; ++y) {
        const unsigned cell = (y / 2) * scale + (scale == 4 ? 1 : 0);
        const unsigned sy = 2 * cell + y % 2;
        const uint8_t *row = g_captured_frame + y * stride;
        for (unsigned x = 0; x < dst_w; ++x) {
            unsigned luma = 0;
            for (unsigned i = 0; i < scale; ++i)
                luma += ref_src_y(src, src_w, x * scale + i, sy);
            assert(row[3 * (x / 2) + 1 + x % 2] == (luma + scale / 2) / scale);
            if (x % 2) continue;
            unsigned chroma = 0;
            for (unsigned i = 0; i < scale; ++i)
                chroma += ref_src_chroma(src, src_w, (x / 2) * scale + i, sy);
            assert(row[3 * (x / 2)] == (chroma + scale / 2) / scale);
        }
    }
    for (size_t i = dst_h * stride; i < g_cap_size; ++i)
        assert(g_captured_frame[i] == (i % 3U ? 16 : 128));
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
    assert(ops && !ops->open(&mode, &desc, profile, &encoder));
    const size_t bytes = (size_t)w * h * 3U / 2U;
    uint8_t *src = malloc(bytes);
    assert(src);
    xiaotai_camera_frame_t raw = {.data = src, .size = bytes,
        .width = w, .height = h, .rows = h, .format = mode.format, .captured_us = 100000};
    xiaotai_media_frame_t frame;
    /* A truncated block is rejected before the scaler, never rounded up. */
    raw.width -= 2;
    assert(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    raw.width = w;
    raw.height -= 1;
    assert(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    raw.height = h;
    --raw.size;
    assert(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    ++raw.size;
    --raw.rows;
    assert(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    ++raw.rows;
    assert(!g_encode_count);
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
        assert(!ops->encode(encoder, &raw, true, &frame));
#ifdef TEST_ROW_ASAN
        __asan_unpoison_memory_region(src, bytes);
#endif
        assert(!ops->release(encoder, &frame));
        verify_downscale(src, w, h, scale);
    }
    assert(!ops->close(encoder));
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
    assert(ops && !ops->open(&mode, &desc, XIAOTAI_H264_VOIP, &encoder));
    const uint16_t rows = (h + 15U) & ~15U;
    const size_t bytes = (size_t)mode.width * rows * 3 / 2;
    uint8_t *src = aligned_alloc(16, bytes);
    assert(src && bytes <= sizeof g_captured_frame);
    fill_ouyy_evyy_pattern(src, mode.width, h, rows);
    xiaotai_camera_frame_t raw = {.data = src, .size = bytes - 1, .width = mode.width,
        .height = h, .rows = rows, .format = mode.format, .captured_us = 100000};
    xiaotai_media_frame_t frame;
    assert(ops->encode(encoder, &raw, true, &frame) == XIAOTAI_ERR_INVALID_ARG);
    assert(!g_encode_count);
    raw.size = bytes;
    assert(!ops->encode(encoder, &raw, true, &frame));
    assert(!ops->release(encoder, &frame));
    assert(g_cap_w == mode.width && g_cap_h == h && g_cap_rows == rows && g_cap_size == bytes);
    assert(!memcmp(src, g_captured_frame, bytes));
    assert(!ops->close(encoder));
    free(src);
}

static xiaotai_frame_result_t slow_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    assert(f->key && f->size == sizeof k_key_au && f->data != k_key_au);
    /* The next encode may finish, but must not overwrite this pinned copy. */
    wait_count(&g_released, 2);
    assert(!memcmp(f->data, k_key_au, f->size) && f->timestamp_ms == 100U);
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
    assert(!xiaotai_media_prepare_profile(g, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP));
    assert(!xiaotai_media_start(g));
}

static xiaotai_signal_t g_entered, g_resume;

static xiaotai_frame_result_t pinned_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    assert(f->data != k_key_au && f->size == sizeof k_key_au);
    xiaotai_signal_give(&g_entered);
    assert(xiaotai_signal_take(&g_resume, 3000));
    assert(!memcmp(f->data, k_key_au, sizeof k_key_au));
    return XIAOTAI_FRAME_OK;
}

static void *take_pinned(void *arg)
{
    uint64_t g = *(uint64_t *)arg;
    assert(xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, pinned_sink) == XIAOTAI_FRAME_OK);
    return NULL;
}

static void *stop_pinned(void *arg)
{
    assert(!xiaotai_media_stop(*(uint64_t *)arg, 0));
    return NULL;
}

static void test_stop_pinned(uint64_t g, xiaotai_h264_profile_t profile)
{
    const int64_t stamps[] = {100000, 166667};
    pthread_t consumer, stopper;
    assert(!xiaotai_signal_init(&g_entered) && !xiaotai_signal_init(&g_resume));
    g_external = true;
    reset_counters();
    g_custom_stamps_us = stamps;
    g_custom_stamps_count = 2;
    g_custom_stamps_idx = 0;
    g_stage_limit = profile == XIAOTAI_H264_LIVE ? STAGE_LIMIT : VOIP_LIMIT;
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    CHECK(!xiaotai_media_prepare_profile(g, &cfg, XIAOTAI_PLAYBACK_DEFAULT, profile));
    CHECK(!xiaotai_media_start(g));
    wait_count(&g_encode_count, 2);
    assert(!pthread_create(&consumer, NULL, take_pinned, &g));
    assert(xiaotai_signal_take(&g_entered, 3000));
    assert(!pthread_create(&stopper, NULL, stop_pinned, &g));
    const int64_t deadline = xiaotai_time_us() + 3000000;
    xiaotai_media_diagnostics_t diag;
    while (xiaotai_media_get_diagnostics(g, &diag) != XIAOTAI_MEDIA_STATE)
        assert(xiaotai_time_us() < deadline);
    CHECK(atomic_load(&g_stage) != NULL);
    xiaotai_signal_give(&g_resume);
    assert(!pthread_join(consumer, NULL) && !pthread_join(stopper, NULL));
    assert(g_finishes == 1 && g_borrowed == g_returned);
    CHECK(!atomic_load(&g_stage));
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
        assert(xiaotai_time_us() < deadline);
        result = xiaotai_media_take(27, XIAOTAI_FRAME_VIDEO, slow_sink);
    } while (result == XIAOTAI_FRAME_AGAIN);
    assert(result == XIAOTAI_FRAME_FAILED);
    poll_one(27);
    assert(g_last_taken_ts_ms == 233 && g_last_key);
    assert(!xiaotai_media_stop(27, 0) && g_borrowed == g_returned);

    /* Both the unpublished next frame and the waiting copy drain on OFF. */
    start_script(28, stamps, 3);
    wait_count(&g_released, 2);
    assert(!xiaotai_media_set_inputs(28, false, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(g_encode_count == 2 && g_borrowed == g_returned);
    assert(!xiaotai_media_stop(28, 0));
    g_external = false;
    start_script(29, stamps, 3);
    wait_count(&g_released, 1);
    assert(!xiaotai_media_stop(29, 0));
    assert(g_encode_count == 1 && g_borrowed == g_returned);
    g_custom_stamps_us = NULL;
}

static void test_staging(uint64_t first, bool duplex)
{
    const int64_t stamps[] = {100000, 166667};
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264,
                                        .down_video = duplex ? XIAOTAI_VIDEO_MJPEG : XIAOTAI_VIDEO_OFF};
    const struct { size_t bytes; bool external, fail; xiaotai_h264_profile_t profile; } cases[] = {
        {20 * 1024, true, false, XIAOTAI_H264_LIVE},
        {45 * 1024, true, false, XIAOTAI_H264_LIVE},
        {STAGE_LIMIT, true, false, XIAOTAI_H264_LIVE},
        {STAGE_LIMIT + 1, true, false, XIAOTAI_H264_LIVE},
        {20 * 1024, false, false, XIAOTAI_H264_LIVE},
        {45 * 1024, true, true, XIAOTAI_H264_LIVE},
        {VOIP_LIMIT, true, false, XIAOTAI_H264_VOIP},
        {VOIP_LIMIT + 1, true, false, XIAOTAI_H264_VOIP},
        {VOIP_LIMIT, true, true, XIAOTAI_H264_VOIP},
    };
    memset(g_idr, 0x55, sizeof g_idr);
    memcpy(g_idr, k_key_au, sizeof k_key_au);
    g_custom_stamps_us = stamps;
    g_custom_stamps_count = 2;
    for (size_t i = 0; i < sizeof cases / sizeof *cases; ++i) {
        if (duplex && cases[i].profile != XIAOTAI_H264_LIVE) continue;
        const uint64_t g = first + i;
        reset_counters();
        g_custom_stamps_idx = 0;
        g_released = g_stage_attempts = 0;
        g_external = cases[i].external;
        g_no_staging = cases[i].fail;
        g_idr_size = cases[i].bytes;
        g_stage_limit = cases[i].profile == XIAOTAI_H264_LIVE ? STAGE_LIMIT : VOIP_LIMIT;
        CHECK(!xiaotai_media_prepare_profile(g, &cfg, XIAOTAI_PLAYBACK_DEFAULT, cases[i].profile));
        CHECK(!g_stage_attempts);
        CHECK(!xiaotai_media_start(g));
        poll_one(g);
        CHECK(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF));
        CHECK(!atomic_load(&g_stage) && g_stage_attempts == (unsigned)g_external);
        g_encode_count = 0;
        g_custom_stamps_idx = 0;
        g_released = 0;
        CHECK(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_LIVE));
        poll_one(g);
        CHECK(!xiaotai_media_stop(g, 0) && g_borrowed == g_returned);
        CHECK(!atomic_load(&g_stage) && g_stage_attempts == 2U * (unsigned)g_external);
    }
    g_idr_size = 0;
    g_no_staging = g_external = false;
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
    const char *quiet = getenv("XIAOTAI_HOST_LOG_QUIET");
    char *saved_quiet = quiet ? strdup(quiet) : NULL;
    assert(!quiet || saved_quiet);
    assert(!unsetenv("XIAOTAI_HOST_LOG_QUIET"));
    FILE *log = tmpfile();
    int saved = dup(STDERR_FILENO);
    assert(log && saved >= 0 && dup2(fileno(log), STDERR_FILENO) >= 0);
    const int64_t stamps[] = {100000, 110000};
    g_timed = true;
    atomic_store(&g_now, 0);
    start_script(32, stamps, 2);
    poll_one(32);
    wait_count(&g_released, 2);
    advance_clock(1999999);
    assert(!fflush(stderr));
    long before = ftell(log);
    advance_clock(2000000);
    assert(!fflush(stderr));
    long boundary = ftell(log);
    advance_clock(4000000);
    assert(!fflush(stderr));
    long idle = ftell(log);
    atomic_store(&g_extra_skip, true);
    wait_count(&g_released, 3);
    advance_clock(6000000);
    assert(!xiaotai_media_stop(32, 0));
    atomic_store(&g_now, 4000000);

    reset_counters();
    g_released = 0;
    g_custom_stamps_idx = 0;
    const xiaotai_media_config_t live = {.video = XIAOTAI_VIDEO_H264};
    CHECK(!xiaotai_media_prepare(33, &live) && !xiaotai_media_start(33));
    poll_one(33);
    wait_count(&g_released, 2);
    advance_clock(6000000);
    advance_clock(6900000);
    advance_clock(6500000); /* rollback within the same window */
    advance_clock(8500000);
    assert(!xiaotai_media_stop(33, 0));
    start_script(34, stamps, 2);
    poll_one(34);
    wait_count(&g_released, 2);
    assert(!xiaotai_media_stop(34, 0));
    start_script(35, stamps, 0);
    advance_clock(9000000);
    assert(!xiaotai_media_stop(35, 0));
    g_timed = false;
    g_custom_stamps_us = NULL;
    assert(!fflush(stderr) && dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    if (saved_quiet) {
        assert(!setenv("XIAOTAI_HOST_LOG_QUIET", saved_quiet, 1));
        free(saved_quiet);
    }
    rewind(log);
    char line[512];
    unsigned lines = 0;
    while (fgets(line, sizeof line, log)) {
        assert(!strstr(line, "uplink_mjpeg"));
        if (!strstr(line, "uplink_enc:")) continue;
        ++lines;
        if (lines == 3) {
            CHECK(strstr(line, "scale_avg_us=0 enc_avg_us=310 pub_wait_avg_us=400 frames=1"));
            continue;
        }
        if (lines == 2) {
            assert(strstr(line, "(media_video) uplink_enc: enc_fps=0.0 pacing_skip=1 "
                                "acq_avg_us=0 scale_avg_us=0 enc_avg_us=0 pub_wait_avg_us=0 frames=0"));
            continue;
        }
        assert(strstr(line, "(media_video) uplink_enc: enc_fps=0.5 pacing_skip=1 "
                            "acq_avg_us=100 scale_avg_us=10 enc_avg_us=320 pub_wait_avg_us=400 frames=1"));
    }
    fclose(log);
    CHECK(lines == 3 && before == 0 && boundary > before && idle == boundary);
}

static void check_scaled_live(uint64_t generation, unsigned scale)
{
    const xiaotai_h264_config_t c = g_open_cfgs[g_open_attempts - 1];
    CHECK(c.width == 1280 / scale && c.height == 960 / scale && c.rows == c.height && c.fps == 20);
    if (scale == 2)
        CHECK(c.bitrate_bps == 1400000 && c.min_qp == 22 && c.max_qp == 40 && c.key_interval == 40);
    else
        CHECK(c.bitrate_bps == 200000 && c.min_qp == 30 && c.max_qp == 46 && c.key_interval == 30);
    CHECK(!xiaotai_media_start(generation));
    poll_one(generation);
    CHECK(g_last_key && !xiaotai_media_stop(generation, 0));
    CHECK(g_encode_count && g_finishes == g_open_succeeds && !g_decoder && g_borrowed == g_returned);
    verify_downscale(g_src_frame, 1280, 960, scale);
}

static void test_crop_input(void)
{
    reset_counters();
    const media_encoder_ops_t *ops = media_encoder_for(XIAOTAI_VIDEO_H264);
    const xiaotai_camera_mode_t target = {1280, 720, XIAOTAI_CAMERA_YUV420_PAIRED, 45};
    media_encoder_t *encoder = NULL;
    xiaotai_media_frame_t packet;
    xiaotai_camera_frame_t raw = {.data = g_src_frame, .size = sizeof g_src_frame - 1,
        .format = target.format, .width = 1280, .height = 960, .rows = 960};
    CHECK(!ops->open(&target, &g_cam_desc, XIAOTAI_H264_LIVE, &encoder));
    CHECK(ops->encode(encoder, &raw, true, &packet) == XIAOTAI_ERR_INVALID_ARG);
    raw.size++;
    raw.rows--;
    CHECK(ops->encode(encoder, &raw, true, &packet) == XIAOTAI_ERR_INVALID_ARG);
    raw.rows++;
    raw.height = 720;
    CHECK(ops->encode(encoder, &raw, true, &packet) == XIAOTAI_ERR_INVALID_ARG);
    raw.height = 960;
    raw.format = XIAOTAI_CAMERA_YUV422;
    CHECK(ops->encode(encoder, &raw, true, &packet) == XIAOTAI_ERR_INVALID_ARG);
    CHECK(!g_encode_count && !ops->close(encoder));
}

static void test_crop_fps(void)
{
    const xiaotai_media_config_t live = {.video = XIAOTAI_VIDEO_H264};
    const uint8_t fps = g_cam_desc.max_fps;
    const uint8_t rates[] = {0, 15, 20, 45};
    const uint8_t expected[] = {20, 15, 20, 20};
    for (unsigned i = 0; i < sizeof rates / sizeof *rates; ++i) {
        reset_counters();
        g_cam_desc.max_fps = rates[i];
        CHECK(!xiaotai_media_prepare(61 + i, &live));
        CHECK(g_open_attempts == 1 && g_open_cfgs[0].width == 1280 && g_open_cfgs[0].height == 720);
        CHECK(g_open_cfgs[0].fps == expected[i]);
        CHECK(!xiaotai_media_stop(61 + i, 0));
    }
    g_cam_desc.max_fps = fps;
}

static void test_crop_pacing(void)
{
    reset_counters();
    int64_t stamps[90];
    for (unsigned i = 0; i < 90; ++i) stamps[i] = 100000 + i * 1000000LL / 45;
    g_custom_stamps_us = stamps;
    g_custom_stamps_count = 90;
    g_custom_stamps_idx = 0;
    g_released = 0;
    const xiaotai_media_config_t live = {.video = XIAOTAI_VIDEO_H264};
    CHECK(!xiaotai_media_prepare(23, &live) && !xiaotai_media_start(23));
    for (unsigned i = 0; i < 40; ++i) poll_one(23);
    wait_count(&g_released, 90);
    CHECK(!xiaotai_media_stop(23, 0));
    CHECK(g_encode_count == 40 && g_borrowed == g_returned);
    g_custom_stamps_us = NULL;
}

/* Send-only calls and calls losing their decoder keep the call layout. */
static void test_call_uplink(void)
{
    xiaotai_media_config_t call = {.playback = true, .decode_audio = true,
                                   .video = XIAOTAI_VIDEO_H264, .down_video = XIAOTAI_VIDEO_MJPEG};
    reset_counters();
    g_decoder_unsupported = true;
    CHECK(!xiaotai_media_prepare_profile(59, &call, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
    CHECK(g_decoder_attempts == 1 && !g_decoder);
    CHECK(g_open_attempts == 1 && g_open_cfgs[0].width == 640 && g_open_cfgs[0].height == 480);
    check_scaled_live(59, 2);

    call.down_video = XIAOTAI_VIDEO_OFF;
    reset_counters();
    CHECK(!xiaotai_media_prepare_profile(60, &call, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
    CHECK(!g_decoder_attempts && !g_decoder);
    CHECK(g_open_attempts == 1 && g_open_cfgs[0].width == 640 && g_open_cfgs[0].height == 480);
    check_scaled_live(60, 2);
}

static void test_live_failures(void)
{
    const xiaotai_media_config_t live = {.video = XIAOTAI_VIDEO_H264};
    const xiaotai_media_config_t call = {.video = XIAOTAI_VIDEO_H264, .down_video = XIAOTAI_VIDEO_MJPEG};
    for (int i = 0; i < 2; ++i) {
        reset_counters();
        g_fail_open_nomem_count = i;
        CHECK(!xiaotai_media_prepare(15 + i, &call) && g_decoder);
        CHECK(g_open_attempts == 1U + i && g_open_cfgs[0].width == 640 && g_open_cfgs[0].bitrate_bps == 1400000);
        check_scaled_live(15 + i, i ? 4 : 2);
    }
    reset_counters();
    g_fail_open_nomem_count = 3;
    CHECK(xiaotai_media_prepare(17, &live) == XIAOTAI_MEDIA_NO_MEMORY && g_open_attempts == 3 && !g_finishes);
    reset_counters();
    g_fail_open_nomem_count = 1;
    g_fail_bulk_alloc_once = 2;
    CHECK(xiaotai_media_prepare(18, &live) == XIAOTAI_MEDIA_NO_MEMORY && g_open_attempts == 3 && g_finishes == 2);
    for (int i = 0; i < 3; ++i) {
        reset_counters();
        g_fail_open_nomem_count = i;
        g_open_error = XIAOTAI_ERR_TIMEOUT;
        CHECK(xiaotai_media_prepare(19 + i, &live) == XIAOTAI_MEDIA_TIMEOUT);
        CHECK(g_open_attempts == 1U + i && !g_open_succeeds);
    }
    reset_counters();
    CHECK(xiaotai_media_prepare_profile(22, &live, 0, XIAOTAI_H264_HD_WIDE) == XIAOTAI_MEDIA_UNSUPPORTED);
    CHECK(!g_open_attempts);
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
    assert(ops->query(&edge, &desc) == XIAOTAI_ERR_NOT_SUPPORTED);
    edge.width = 1280;
    edge.height = 719;
    assert(ops->query(&edge, &desc) == XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};

    /* Uplink LIVE crops whole chroma pairs without a scaling allocation. */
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
    CHECK(xiaotai_media_prepare(1, &cfg) == XIAOTAI_MEDIA_OK);
    CHECK(g_open_attempts == 1U && g_open_succeeds == 1U);
    CHECK(g_open_cfgs[0].width == 1280 && g_open_cfgs[0].height == 720 && g_open_cfgs[0].rows == 720);
    CHECK(g_open_cfgs[0].fps == 20 && g_open_cfgs[0].bitrate_bps == 2000000 && !g_bulk_alloc_calls);
    CHECK(g_open_cfgs[0].min_qp == 24 && g_open_cfgs[0].max_qp == 42 && g_open_cfgs[0].key_interval == 40);
    CHECK(!xiaotai_media_start(1));
    poll_one(1);
    CHECK(!xiaotai_media_stop(1, 0));
    CHECK(g_encode_count && g_finishes == 1 && g_cam_opens == g_cam_closes && !g_bulk_alloc_calls);

    reset_counters();
    g_fail_open_nomem_count = 1;
    CHECK(!xiaotai_media_prepare(2, &cfg));
    CHECK(g_open_attempts == 2 && g_open_cfgs[0].width == 1280);
    check_scaled_live(2, 2);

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
    CHECK(xiaotai_media_prepare(3, &cfg) == XIAOTAI_MEDIA_OK);
    CHECK(g_open_attempts == 2U && g_open_succeeds == 1U);
    CHECK(g_open_cfgs[0].width == 640U && g_open_cfgs[0].height == 480U && g_open_cfgs[0].fps == 15U);
    CHECK(g_open_cfgs[1].width == 320U && g_open_cfgs[1].height == 240U && g_open_cfgs[1].rows == 240U);
    CHECK(g_open_cfgs[1].fps == 15U && g_open_cfgs[1].bitrate_bps == 200000U &&
          g_open_cfgs[1].min_qp == 30U && g_open_cfgs[1].max_qp == 46U && g_open_cfgs[1].key_interval == 30U);
    assert(xiaotai_media_start(3) == XIAOTAI_MEDIA_OK);
    poll_one(3);
    assert(xiaotai_media_stop(3, 0) == XIAOTAI_MEDIA_OK);
    assert(g_encode_count >= 1U && g_finishes == 1U);
    verify_downscale(g_src_frame, 640, 480, 2);

    g_src_w = g_cam_desc.max_width = 1280;
    g_src_rows = g_src_h = g_cam_desc.max_height = 960;
    g_src_frame_bytes = sizeof g_src_frame;
    g_cam_desc.max_fps = 45;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    for (unsigned alloc = 0; alloc < 2; ++alloc) {
        reset_counters();
        g_fail_open_nomem_count = alloc ? 1 : 2;
        g_fail_bulk_alloc_once = alloc;
        CHECK(!xiaotai_media_prepare(4 + alloc, &cfg));
        CHECK(g_open_attempts == 3 && g_open_cfgs[0].width == 1280 && g_open_cfgs[1].width == 640);
        CHECK(g_open_cfgs[1].bitrate_bps == 1400000 && g_finishes == alloc);
        check_scaled_live(4 + alloc, 4);
    }

    /* 6. Native 640x480 LIVE (no NO_MEM) -> zero downscale, 1.4 Mbps / qp 22..40 / gop 40. */
    reset_counters();
    g_src_w = 640;
    g_src_h = 480;
    g_src_rows = 480;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    g_cam_desc.max_width = 640;
    g_cam_desc.max_height = 480;
    CHECK(xiaotai_media_prepare(6, &cfg) == XIAOTAI_MEDIA_OK);
    CHECK(g_open_attempts == 1U && g_open_cfgs[0].width == 640U && g_open_cfgs[0].height == 480U);
    CHECK(g_open_cfgs[0].bitrate_bps == 1400000U && g_open_cfgs[0].min_qp == 22U && g_open_cfgs[0].max_qp == 40U &&
           g_open_cfgs[0].key_interval == 40U);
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
    CHECK(xiaotai_media_prepare_profile(8, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) == XIAOTAI_MEDIA_OK);
    CHECK(g_open_attempts == 1U && g_open_succeeds == 1U);
    CHECK(g_open_cfgs[0].width == 320U && g_open_cfgs[0].height == 240U && g_open_cfgs[0].rows == 240U);
    CHECK(g_open_cfgs[0].fps == 15U && g_open_cfgs[0].bitrate_bps == 200000U);
    CHECK(g_open_cfgs[0].min_qp == 30U && g_open_cfgs[0].max_qp == 46U && g_open_cfgs[0].key_interval == 30U);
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
    CHECK(xiaotai_media_prepare_profile(9, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) == XIAOTAI_MEDIA_OK);
    CHECK(g_open_attempts == 1U && g_open_succeeds == 1U);
    CHECK(g_open_cfgs[0].width == 320U && g_open_cfgs[0].height == 240U && g_open_cfgs[0].rows == 240U);
    CHECK(g_open_cfgs[0].fps == 15U && g_open_cfgs[0].bitrate_bps == 200000U);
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
    CHECK(xiaotai_media_prepare_profile(10, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) == XIAOTAI_MEDIA_OK);
    CHECK(g_open_attempts == 1U && g_open_cfgs[0].width == 320U && g_open_cfgs[0].height == 240U);
    CHECK(g_open_cfgs[0].fps == 10U && g_open_cfgs[0].bitrate_bps == 200000U);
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

    /* Three capture ticks with jitter. Two ticks or repeated early frames
     * must not buy a sustained rate above the negotiated ceiling. */
    g_src_w = g_cam_desc.max_width = 1280;
    g_src_rows = g_src_h = g_cam_desc.max_height = 960;
    g_src_frame_bytes = (size_t)g_src_w * g_src_rows * 3U / 2U;
    fill_ouyy_evyy_pattern(g_src_frame, g_src_w, g_src_h, g_src_rows);
    g_cam_desc.max_fps = 45;
    test_crop_input();
    test_live_failures();
    test_crop_pacing();
    static const int64_t jitter[] = {100000, 144444, 161500, 188889, 222999, 233333, 255555, 300000};
    start_script(26, jitter, sizeof jitter / sizeof *jitter);
    const uint32_t expected[] = {100, 161, 233, 300};
    for (unsigned i = 0; i < sizeof expected / sizeof *expected; ++i) {
        poll_one(26);
        assert(g_last_taken_ts_ms == expected[i]);
    }
    assert(!xiaotai_media_stop(26, 0));
    assert(g_encode_count == 4 && g_borrowed == g_returned);
    g_custom_stamps_us = NULL;

    test_slow_consumer();
    test_uplink_stats();
    test_stop_pinned(36, XIAOTAI_H264_VOIP);
    test_stop_pinned(37, XIAOTAI_H264_LIVE);
    test_staging(40, false);
    test_staging(50, true);
    test_call_uplink();
    test_crop_fps();
    printf("core_media_h264_downscale: PASS\n");
    return 0;
}
