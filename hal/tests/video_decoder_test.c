// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_video_decoder.h"
#include "video_decoder_internal.h"

#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const xiaotai_board_ops_t s_board;
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &s_board; }

struct xt_video_decoder {
    xt_video_decoder_config_t cfg;
    uint8_t pixels[2][32U * 32U * 2U];
    unsigned calls;
};

static atomic_bool s_hold;
static atomic_bool s_entered;
static int s_prewarm_calls;
static xiaotai_err_t s_prewarm_err;
static xiaotai_err_t s_open_err;
static xiaotai_err_t s_decode_err;
static xiaotai_err_t s_close_err;
static bool s_bad_frame_shape;
static uint8_t s_cap_max_output_buffers = 2U;
static xiaotai_hal_video_decoder_t *s_active;

xiaotai_err_t xt_video_decoder_query(xiaotai_codec_t codec, xt_video_decoder_caps_t *caps)
{
    if (codec != XIAOTAI_CODEC_JPEG) return XIAOTAI_ERR_NOT_SUPPORTED;
    *caps = (xt_video_decoder_caps_t){
        .output_pixels = 1U << XT_VIDEO_PIXEL_RGB565,
        .max_width = 1280U,
        .max_height = 960U,
        .max_pixels = 1280U * 960U,
        .dim_align = 16U,
        .supports_swap_bytes = true,
        .max_output_buffers = s_cap_max_output_buffers,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_prewarm(xiaotai_codec_t codec)
{
    if (codec != XIAOTAI_CODEC_JPEG) return XIAOTAI_ERR_NOT_SUPPORTED;
    ++s_prewarm_calls;
    return s_prewarm_err;
}

xiaotai_err_t xt_video_decoder_open(const xt_video_decoder_config_t *config,
                                    xt_video_decoder_t **out)
{
    if (s_open_err != XIAOTAI_OK) return s_open_err;
    xt_video_decoder_t *dev = calloc(1U, sizeof(*dev));
    if (!dev) return XIAOTAI_ERR_NO_MEM;
    dev->cfg = *config;
    *out = dev;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_decode(xt_video_decoder_t *dev,
                                      const uint8_t *bitstream, size_t size,
                                      xt_video_decoder_frame_t *frame)
{
    (void)bitstream;
    (void)size;
    if (atomic_load(&s_hold)) {
        atomic_store(&s_entered, true);
        while (atomic_load(&s_hold)) {}
    }
    if (s_decode_err != XIAOTAI_OK) return s_decode_err;
    ++dev->calls;
    const uint8_t slot = frame->slot_index < 2U ? frame->slot_index : 0U;
    memset(dev->pixels[slot], (int)(0x30U + (dev->calls & 0x3FU)), sizeof(dev->pixels[slot]));
    *frame = (xt_video_decoder_frame_t){
        .data = dev->pixels[slot],
        .size = sizeof(dev->pixels[slot]),
        .width = 24U,
        .height = 20U,
        .padded_width = s_bad_frame_shape ? 16U : 32U,
        .padded_height = 32U,
        .stride_bytes = 64U,
        .pixel = XT_VIDEO_PIXEL_RGB565,
        .swap_bytes = dev->cfg.swap_bytes,
        .decode_us = 1234U,
        .slot_index = slot,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_close(xt_video_decoder_t *dev)
{
    free(dev);
    return s_close_err;
}

typedef struct {
    xiaotai_hal_video_decoder_t *dec;
    xiaotai_hal_video_frame_t frame;
    xiaotai_err_t err;
} decode_worker_ctx_t;

static void *decode_worker(void *arg)
{
    static const uint8_t s_bs[4] = {0xFFU, 0xD8U, 0xFFU, 0xD9U};
    decode_worker_ctx_t *ctx = (decode_worker_ctx_t *)arg;
    ctx->err = xiaotai_hal_video_decoder_decode(ctx->dec, s_bs, sizeof(s_bs), &ctx->frame);
    return NULL;
}

int main(void)
{
    xiaotai_hal_video_cover_t *cover = (xiaotai_hal_video_cover_t *)(uintptr_t)1;
    assert(xiaotai_hal_video_cover_open(16, 32, &cover) == XIAOTAI_ERR_NOT_SUPPORTED && !cover);
    assert(xiaotai_hal_video_cover_open(0, 32, &cover) == XIAOTAI_ERR_INVALID_ARG && !cover);
    assert(xiaotai_hal_video_cover_rotate90(NULL, NULL, NULL, 0) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_hal_video_cover_close(NULL);

    static const uint8_t bs[4] = {0xFFU, 0xD8U, 0xFFU, 0xD9U};
    xiaotai_hal_video_decoder_caps_t caps = {0};
    xiaotai_hal_video_decoder_config_t cfg = {
        .codec = XIAOTAI_CODEC_JPEG,
        .output_pixel = XIAOTAI_PIXEL_RGB565,
        .swap_bytes = false,
        .max_width = 640U,
        .max_height = 480U,
        .timeout_ms = 200U,
    };
    xiaotai_hal_video_decoder_t *dec = (xiaotai_hal_video_decoder_t *)1;
    xiaotai_hal_video_frame_t frame = {0};

    /* Pre-HAL-init state checks. */
    assert(xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_JPEG, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_JPEG, &caps) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == XIAOTAI_ERR_INVALID_STATE);
    assert(s_prewarm_calls == 0);
    assert(xiaotai_hal_video_decoder_open(&cfg, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_video_decoder_open(NULL, &dec) == XIAOTAI_ERR_INVALID_ARG && dec == NULL);
    assert(xiaotai_hal_video_decoder_open(&cfg, &dec) == XIAOTAI_ERR_INVALID_STATE && dec == NULL);
    assert(xiaotai_hal_video_decoder_decode(NULL, bs, sizeof(bs), &frame) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_video_decoder_release(NULL, &frame) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_video_decoder_close(NULL) == XIAOTAI_ERR_INVALID_ARG);

    assert(xiaotai_hal_init() == XIAOTAI_OK);

    /* Query & prewarm. */
    assert(xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_H264, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_hal_video_decoder_query(XIAOTAI_CODEC_JPEG, &caps) == XIAOTAI_OK);
    assert(caps.output_pixels == (1U << (unsigned)XIAOTAI_PIXEL_RGB565));
    assert(caps.max_width == 1280U && caps.max_height == 960U && caps.dim_align == 16U);
    assert(caps.supports_swap_bytes);

    assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_H264) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG) == XIAOTAI_OK && s_prewarm_calls == 1);

    /* Open validation. */
    xiaotai_hal_video_decoder_config_t bad_cfg = cfg;
    bad_cfg.codec = XIAOTAI_CODEC_H264;
    assert(xiaotai_hal_video_decoder_open(&bad_cfg, &dec) == XIAOTAI_ERR_NOT_SUPPORTED && dec == NULL);
    bad_cfg = cfg;
    bad_cfg.output_pixel = XIAOTAI_PIXEL_RGB888;
    assert(xiaotai_hal_video_decoder_open(&bad_cfg, &dec) == XIAOTAI_ERR_NOT_SUPPORTED && dec == NULL);
    bad_cfg = cfg;
    bad_cfg.max_width = 2000U;
    assert(xiaotai_hal_video_decoder_open(&bad_cfg, &dec) == XIAOTAI_ERR_INVALID_SIZE && dec == NULL);
    bad_cfg = cfg;
    bad_cfg.max_height = 2000U;
    assert(xiaotai_hal_video_decoder_open(&bad_cfg, &dec) == XIAOTAI_ERR_INVALID_SIZE && dec == NULL);
    s_open_err = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_hal_video_decoder_open(&cfg, &dec) == XIAOTAI_ERR_NO_MEM && dec == NULL);
    s_open_err = XIAOTAI_OK;

    assert(xiaotai_hal_video_decoder_open(&cfg, &dec) == XIAOTAI_OK && dec != NULL);
    s_active = dec;

    /* Invalid decode args. */
    assert(xiaotai_hal_video_decoder_decode(dec, NULL, sizeof(bs), &frame) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_video_decoder_decode(dec, bs, 0U, &frame) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), NULL) == XIAOTAI_ERR_INVALID_ARG);

    /* Normal decode + BUSY while on loan MUST NOT corrupt active frame or pixels. */
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &frame) == XIAOTAI_OK);
    assert(frame.data != NULL && frame.size == 32U * 32U * 2U);
    assert(frame.width == 24U && frame.height == 20U);
    assert(frame.padded_width == 32U && frame.padded_height == 32U && frame.stride_bytes == 64U);
    assert(frame.release_ctx != NULL);

    const xiaotai_hal_video_frame_t saved_frame = frame;
    uint8_t saved_pixels[32U * 32U * 2U];
    memcpy(saved_pixels, frame.data, sizeof(saved_pixels));

    /* Same frame descriptor pointer while on loan: BUSY, descriptor and pixels intact. */
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &frame) == XIAOTAI_ERR_BUSY);
    assert(memcmp(&frame, &saved_frame, sizeof(frame)) == 0);
    assert(memcmp(frame.data, saved_pixels, sizeof(saved_pixels)) == 0);

    /* Separate frame descriptor pointer while on loan: BUSY, active loan intact. */
    xiaotai_hal_video_frame_t other_frame = {.width = 77U};
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &other_frame) == XIAOTAI_ERR_BUSY);
    assert(other_frame.width == 77U);
    assert(memcmp(&frame, &saved_frame, sizeof(frame)) == 0);
    assert(memcmp(frame.data, saved_pixels, sizeof(saved_pixels)) == 0);

    /* Close while on loan -> BUSY, handle stays live. */
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_ERR_BUSY);

    /* Tampered copy or wrong handle release -> INVALID_STATE, active loan intact. */
    xiaotai_hal_video_frame_t copy = frame;
    assert(xiaotai_hal_video_decoder_release(dec, &copy) == XIAOTAI_ERR_INVALID_STATE);
    frame.width = 99U;
    assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_ERR_INVALID_STATE);
    frame.width = saved_frame.width;

    xiaotai_hal_video_decoder_t *dec2 = NULL;
    assert(xiaotai_hal_video_decoder_open(&cfg, &dec2) == XIAOTAI_OK && dec2 != NULL && dec2 != dec);
    assert(xiaotai_hal_video_decoder_release(dec2, &frame) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_video_decoder_close(dec2) == XIAOTAI_OK);

    /* Valid release clears descriptor; duplicate release rejected. */
    assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_OK);
    assert(frame.data == NULL && frame.size == 0U && frame.release_ctx == NULL);
    assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_ERR_INVALID_STATE);

    /* Concurrent decode/close on the same handle returns BUSY without corrupting in-flight work. */
    atomic_store(&s_entered, false);
    atomic_store(&s_hold, true);
    decode_worker_ctx_t wctx = {.dec = dec};
    pthread_t th;
    assert(pthread_create(&th, NULL, decode_worker, &wctx) == 0);
    while (!atomic_load(&s_entered)) {}
    xiaotai_hal_video_frame_t busy_frame = {.width = 55U};
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &busy_frame) == XIAOTAI_ERR_BUSY);
    assert(busy_frame.width == 55U);
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_ERR_BUSY);
    atomic_store(&s_hold, false);
    assert(pthread_join(th, NULL) == 0);
    assert(wctx.err == XIAOTAI_OK && wctx.frame.data != NULL);
    assert(xiaotai_hal_video_decoder_release(dec, &wctx.frame) == XIAOTAI_OK);

    /* Backend error and invalid output shape clear *frame and create no loan. */
    s_decode_err = XIAOTAI_ERR_TIMEOUT;
    frame.width = 123U;
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &frame) == XIAOTAI_ERR_TIMEOUT);
    assert(frame.data == NULL && frame.width == 0U && frame.release_ctx == NULL);
    s_decode_err = XIAOTAI_OK;

    s_bad_frame_shape = true;
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &frame) == XIAOTAI_FAIL);
    assert(frame.data == NULL && frame.release_ctx == NULL);
    s_bad_frame_shape = false;

    /* Continuous 500-iteration decode/release loop with zero leaks. */
    for (unsigned i = 0U; i < 500U; ++i) {
        assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &frame) == XIAOTAI_OK);
        assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_OK);
    }

    s_close_err = XIAOTAI_FAIL;
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_FAIL);
    s_close_err = XIAOTAI_OK;

    /* Repeated open/decode/release/close cycles with zero leaks. */
    for (unsigned i = 0U; i < 50U; ++i) {
        assert(xiaotai_hal_video_decoder_open(&cfg, &dec) == XIAOTAI_OK);
        assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &frame) == XIAOTAI_OK);
        assert(xiaotai_hal_video_decoder_release(dec, &frame) == XIAOTAI_OK);
        assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_OK);
    }

    /* Single-slot backend (max_output_buffers == 0 or 1) MUST reject output_buffers == 2
     * with NOT_SUPPORTED (no silent clamp), while output_buffers == 0 or 1 opens cleanly. */
    for (uint8_t cap = 0U; cap <= 1U; ++cap) {
        s_cap_max_output_buffers = cap;
        xiaotai_hal_video_decoder_config_t single_cfg = cfg;
        single_cfg.output_buffers = 2U;
        assert(xiaotai_hal_video_decoder_open(&single_cfg, &dec) == XIAOTAI_ERR_NOT_SUPPORTED && dec == NULL);
        single_cfg.output_buffers = 1U;
        assert(xiaotai_hal_video_decoder_open(&single_cfg, &dec) == XIAOTAI_OK && dec != NULL);
        xiaotai_hal_video_frame_t sf0 = {0}, sf1 = {.width = 44U};
        assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &sf0) == XIAOTAI_OK);
        assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &sf1) == XIAOTAI_ERR_BUSY && sf1.width == 44U);
        assert(xiaotai_hal_video_decoder_release(dec, &sf0) == XIAOTAI_OK);
        assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_OK);
    }
    s_cap_max_output_buffers = 2U;

    /* Ping-pong 2-slot mode: two independent concurrent loans, arbitrary release order,
     * invalid release / failed decode isolation, and close/overflow guards. */
    xiaotai_hal_video_decoder_config_t pp_cfg = cfg;
    pp_cfg.output_buffers = 3U;
    assert(xiaotai_hal_video_decoder_open(&pp_cfg, &dec) == XIAOTAI_ERR_NOT_SUPPORTED && dec == NULL);
    pp_cfg.output_buffers = 2U;
    assert(xiaotai_hal_video_decoder_open(&pp_cfg, &dec) == XIAOTAI_OK && dec != NULL);
    xiaotai_hal_video_frame_t f0 = {0}, f1 = {0}, f2 = {.width = 88U};
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &f0) == XIAOTAI_OK);
    const xiaotai_hal_video_frame_t f0_saved = f0;
    const uint8_t b0 = f0.data[0];
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &f0) == XIAOTAI_ERR_BUSY);
    assert(memcmp(&f0, &f0_saved, sizeof(f0)) == 0);
    /* Failed decode into second slot clears *f1 and leaves active loan f0 untouched. */
    s_decode_err = XIAOTAI_ERR_TIMEOUT;
    f1.width = 77U;
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &f1) == XIAOTAI_ERR_TIMEOUT);
    assert(f1.data == NULL && f1.width == 0U && f1.release_ctx == NULL);
    assert(memcmp(&f0, &f0_saved, sizeof(f0)) == 0 && f0.data[0] == b0);
    s_decode_err = XIAOTAI_OK;
    /* Decode second slot succeeds independently. */
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &f1) == XIAOTAI_OK);
    const xiaotai_hal_video_frame_t f1_saved = f1;
    const uint8_t b1 = f1.data[0];
    assert(f1.data != f0.data && f0.data[0] == b0);
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &f2) == XIAOTAI_ERR_BUSY && f2.width == 88U);
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_ERR_BUSY);
    /* Invalid release (copy / tampered) leaves both active loans intact. */
    xiaotai_hal_video_frame_t bad_copy = f1;
    assert(xiaotai_hal_video_decoder_release(dec, &bad_copy) == XIAOTAI_ERR_INVALID_STATE);
    assert(memcmp(&f0, &f0_saved, sizeof(f0)) == 0 && f0.data[0] == b0);
    assert(memcmp(&f1, &f1_saved, sizeof(f1)) == 0 && f1.data[0] == b1);
    /* Reverse-order (LIFO) release: release f1 first, f0 stays intact and close still BUSY. */
    assert(xiaotai_hal_video_decoder_release(dec, &f1) == XIAOTAI_OK);
    assert(f1.data == NULL && f1.release_ctx == NULL);
    assert(memcmp(&f0, &f0_saved, sizeof(f0)) == 0 && f0.data[0] == b0);
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_ERR_BUSY);
    /* Reuse freed slot, then FIFO release f0 followed by f1. */
    assert(xiaotai_hal_video_decoder_decode(dec, bs, sizeof(bs), &f1) == XIAOTAI_OK);
    assert(f1.data != f0.data && f0.data[0] == b0);
    assert(xiaotai_hal_video_decoder_release(dec, &f0) == XIAOTAI_OK);
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_hal_video_decoder_release(dec, &f1) == XIAOTAI_OK);
    assert(xiaotai_hal_video_decoder_close(dec) == XIAOTAI_OK);

    (void)s_active;
    puts("hal_video_decoder: ok");
    return 0;
}
