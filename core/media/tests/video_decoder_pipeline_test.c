// SPDX-License-Identifier: MIT
/* Host regression suite for the L4b downlink MJPEG decoder pipeline
 * (core/media/src/video.c + core/media/src/pipeline.c +
 * hal/src/video_decoder.c + live_assembly.h borrowed video frame source):
 *   1. Real down_mask / duplex_mask capability reporting & graceful degradation
 *      to uplink-only when hardware decoder query/open returns NOT_SUPPORTED.
 *   2. End-to-end MJPEG submit -> hal decode -> acquire -> release lifecycle,
 *      display swap_bytes passthrough, stride/width/height validation.
 *   3. Malformed / odd-stride / undersized decoded output rejected and
 *      immediately released without exposing to L1.
 *   4. sequence wrap-around 0xFFFFFFFF -> 1U (never 0) and deduplication.
 *   5. Slow-screen drop-oldest / keep-newest release of unconsumed frames, plus
 *      nonblocking AGAIN when a frame is actively borrowed by L1.
 *   6. Multi-threaded ASan/UBSan/LSan concurrent borrow + stop/close stress
 *      proving close() waits unlocked for L1 release() before closing HAL
 *      decoder (0 UAF, 0 deadlock, 0 leak). */
#include "xiaotai/board_ops.h"
#include "xiaotai/hal_video_decoder.h"
#include "xiaotai/live_assembly.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/os.h"
#include "video_decoder_internal.h"

#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern void media_hw_decoder_test_set_sequence(uint32_t seq);
extern void media_hw_decoder_test_get_stats(uint32_t *rx_frames, uint32_t *dec_frames,
                                            uint32_t *drop_again, uint32_t *drop_overwritten);

/* ---- Minimal valid MJPEG frame (SOI + EOI) ---- */
static const uint8_t k_valid_jpeg[] = {0xFFU, 0xD8U, 0xFFU, 0xE0U, 0x00U, 0x02U, 0xFFU, 0xD9U};

/* ---- Fake camera + display board ---- */
static uint32_t s_disp_flags = 0U;
static bool s_has_display = true;
static bool s_has_camera = true;
static uint8_t s_cam_jpeg[] = {0xFFU, 0xD8U, 0x11U, 0x22U, 0xFFU, 0xD9U};
static atomic_uint s_cam_borrowed;

static xiaotai_err_t cam_power(void *p, bool on)
{
    (void)p;
    (void)on;
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_open(void *p, const xiaotai_camera_mode_t *m)
{
    (void)p;
    (void)m;
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_close(void *p)
{
    (void)p;
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_borrow(void *p, xiaotai_camera_frame_t *f)
{
    (void)p;
    atomic_fetch_add(&s_cam_borrowed, 1U);
    *f = (xiaotai_camera_frame_t){
        .data = s_cam_jpeg,
        .size = sizeof(s_cam_jpeg),
        .width = 320U,
        .height = 240U,
        .rows = 240U,
        .format = XIAOTAI_CAMERA_JPEG,
        .captured_us = xiaotai_time_us(),
    };
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_release(void *p, xiaotai_camera_frame_t *f)
{
    (void)p;
    (void)f;
    return XIAOTAI_OK;
}
static const xiaotai_camera_t *board_camera(void *p, size_t i)
{
    (void)p;
    static const xiaotai_camera_t cam = {
        .desc = {.formats = XIAOTAI_CAMERA_JPEG, .max_width = 320U, .max_height = 240U, .max_fps = 15U},
        .set_power = cam_power,
        .open = cam_open,
        .close = cam_close,
        .borrow = cam_borrow,
        .release = cam_release,
    };
    return (s_has_camera && i == 0U) ? &cam : NULL;
}

static xiaotai_err_t disp_open(void *p, xiaotai_display_handles_t *handles)
{
    (void)p;
    (void)handles;
    return XIAOTAI_OK;
}
static xiaotai_err_t disp_present(void *p, const xiaotai_rect_t *r, const void *px)
{
    (void)p;
    (void)r;
    (void)px;
    return XIAOTAI_OK;
}
static const xiaotai_display_t *board_display(void *p, size_t i)
{
    (void)p;
    static xiaotai_display_t disp = {
        .desc = {.width = 800U, .height = 480U, .pixel = XIAOTAI_PIXEL_RGB565},
        .open = disp_open,
        .present = disp_present,
    };
    disp.desc.flags = s_disp_flags;
    return (s_has_display && i == 0U) ? &disp : NULL;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t ops = {.display = board_display, .camera = board_camera};
    return &ops;
}

/* ---- Fake xt_video_decoder backend ---- */
struct xt_video_decoder {
    xt_video_decoder_config_t cfg;
    uint8_t *pixels[2];
    uint8_t slot_count;
    size_t pixels_size;
    unsigned seq;
};

static atomic_bool s_hw_supported = true;
static atomic_bool s_hw_supports_swap = true;
static atomic_uint s_hw_max_output_buffers = 1U;
static atomic_int s_open_err = XIAOTAI_OK;
static atomic_int s_decode_err = XIAOTAI_OK;
static atomic_bool s_odd_stride = false;
static atomic_uint s_open_calls;
static atomic_uint s_close_calls;
static atomic_uint s_decode_calls;
static atomic_bool s_last_open_swap;
static atomic_int s_ui_holding_loan;
static atomic_uint s_close_while_ui_held;
static atomic_bool s_decode_gate_enable;
static atomic_bool s_decode_gate_entered;
static atomic_bool s_decode_gate_release;

xiaotai_err_t xt_video_decoder_query(xiaotai_codec_t codec, xt_video_decoder_caps_t *caps)
{
    if (codec != XIAOTAI_CODEC_JPEG || !atomic_load(&s_hw_supported)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    *caps = (xt_video_decoder_caps_t){
        .output_pixels = 1U << XT_VIDEO_PIXEL_RGB565,
        .max_width = 1280U,
        .max_height = 960U,
        .max_pixels = 1280U * 960U,
        .dim_align = 16U,
        .supports_swap_bytes = atomic_load(&s_hw_supports_swap),
        .max_output_buffers = (uint8_t)atomic_load(&s_hw_max_output_buffers),
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_prewarm(xiaotai_codec_t codec)
{
    return (codec == XIAOTAI_CODEC_JPEG && atomic_load(&s_hw_supported)) ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xt_video_decoder_open(const xt_video_decoder_config_t *config, xt_video_decoder_t **out)
{
    atomic_store(&s_last_open_swap, config->swap_bytes);
    const xiaotai_err_t err = (xiaotai_err_t)atomic_load(&s_open_err);
    if (err != XIAOTAI_OK) return err;
    xt_video_decoder_t *dev = calloc(1U, sizeof(*dev));
    if (!dev) return XIAOTAI_ERR_NO_MEM;
    dev->cfg = *config;
    dev->slot_count = config->output_buffers ? config->output_buffers : 1U;
    dev->pixels_size = 32U * 32U * 2U + 64U;
    for (uint8_t i = 0U; i < dev->slot_count; ++i) {
        dev->pixels[i] = malloc(dev->pixels_size);
        if (!dev->pixels[i]) {
            for (uint8_t j = 0U; j < i; ++j) free(dev->pixels[j]);
            free(dev);
            return XIAOTAI_ERR_NO_MEM;
        }
        memset(dev->pixels[i], 0, dev->pixels_size);
    }
    atomic_fetch_add(&s_open_calls, 1U);
    *out = dev;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_decode(xt_video_decoder_t *dev, const uint8_t *bitstream, size_t size,
                                      xt_video_decoder_frame_t *frame)
{
    (void)size;
    atomic_fetch_add(&s_decode_calls, 1U);
    if (atomic_load(&s_decode_gate_enable)) {
        atomic_store(&s_decode_gate_entered, true);
        while (!atomic_load(&s_decode_gate_release)) xiaotai_delay_ms(1U);
    }
    const xiaotai_err_t err = (xiaotai_err_t)atomic_load(&s_decode_err);
    if (err != XIAOTAI_OK) return err;

    const uint8_t slot = frame->slot_index < dev->slot_count ? frame->slot_index : 0U;
    ++dev->seq;
    /* Stamp bitstream[2] + seq into pixels so drop-oldest tests verify exact newest frame. */
    const uint8_t tag = (size > 2U) ? bitstream[2] : (uint8_t)dev->seq;
    memset(dev->pixels[slot], (int)tag, dev->pixels_size);
    const uint32_t stride = atomic_load(&s_odd_stride) ? 65U : 64U;
    *frame = (xt_video_decoder_frame_t){
        .data = dev->pixels[slot],
        .size = 32U * stride,
        .width = 24U,
        .height = 20U,
        .padded_width = 32U,
        .padded_height = 32U,
        .stride_bytes = stride,
        .pixel = XT_VIDEO_PIXEL_RGB565,
        .swap_bytes = dev->cfg.swap_bytes,
        .decode_us = 900U,
        .slot_index = slot,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_decoder_close(xt_video_decoder_t *dev)
{
    if (atomic_load(&s_ui_holding_loan) != 0) {
        atomic_fetch_add(&s_close_while_ui_held, 1U);
    }
    atomic_fetch_add(&s_close_calls, 1U);
    /* Freeing dev->pixels immediately makes any UAF from UI reader fatal under ASan! */
    for (uint8_t i = 0U; i < dev->slot_count; ++i) free(dev->pixels[i]);
    free(dev);
    return XIAOTAI_OK;
}

/* ---- Concurrent borrow + stop stress worker ---- */
typedef struct {
    xiaotai_live_video_source_t src;
    atomic_bool stop;
    atomic_uint acquired;
    atomic_uint checksum;
    atomic_bool hold_entered;
    atomic_bool release_gate;
    bool gated_mode;
} ui_stress_ctx_t;

static void *ui_borrow_thread(void *arg)
{
    ui_stress_ctx_t *ctx = (ui_stress_ctx_t *)arg;
    uint32_t last_seq = 0U;
    while (!atomic_load(&ctx->stop)) {
        xiaotai_live_video_frame_t frame = {0};
        if (ctx->src.acquire(ctx->src.ctx, last_seq, &frame)) {
            atomic_fetch_add(&s_ui_holding_loan, 1);
            assert(frame.pixels != NULL && frame.width == 24U && frame.height == 20U);
            assert((frame.stride_bytes & 1U) == 0U && frame.stride_bytes >= (uint32_t)frame.width * 2U);
            assert(frame.size >= (size_t)frame.height * frame.stride_bytes);
            assert(frame.sequence != 0U && frame.sequence != last_seq);
            assert(frame.rotation_deg == 0U);
            if (ctx->gated_mode) {
                atomic_store(&ctx->hold_entered, true);
                while (!atomic_load(&ctx->release_gate)) {
                    xiaotai_delay_ms(1U);
                }
            }
            /* Read every visible pixel byte to catch any concurrent UAF under ASan. */
            uint32_t sum = 0U;
            for (uint16_t y = 0U; y < frame.height; ++y) {
                const uint8_t *row = frame.pixels + (size_t)y * frame.stride_bytes;
                for (uint16_t x = 0U; x < frame.width * 2U; ++x) {
                    sum += row[x];
                }
            }
            atomic_fetch_add(&ctx->checksum, sum);
            atomic_fetch_add(&ctx->acquired, 1U);
            last_seq = frame.sequence;
            if (!ctx->gated_mode) {
                xiaotai_delay_ms(1U);
            }
            atomic_fetch_sub(&s_ui_holding_loan, 1);
            ctx->src.release(ctx->src.ctx, &frame);
            if (ctx->gated_mode) break;
        } else {
            xiaotai_delay_ms(1U);
        }
    }
    return NULL;
}

typedef struct {
    uint64_t gen;
    xiaotai_media_status_t rc;
    atomic_bool done;
} stop_ctx_t;

static void *stop_thread(void *arg)
{
    stop_ctx_t *ctx = (stop_ctx_t *)arg;
    ctx->rc = xiaotai_media_stop(ctx->gen, 0U);
    atomic_store(&ctx->done, true);
    return NULL;
}

typedef struct {
    uint64_t gen;
    const xiaotai_media_frame_t *pkt;
    xiaotai_frame_result_t rc;
} submit_ctx_t;

static void *submit_thread(void *arg)
{
    submit_ctx_t *ctx = (submit_ctx_t *)arg;
    ctx->rc = xiaotai_media_submit(ctx->gen, ctx->pkt);
    return NULL;
}

int main(void)
{
    /* 1. Capabilities before HAL init: down_mask == 0, duplex_mask == 0. */
    xiaotai_media_video_capabilities_t caps = {0};
    assert(xiaotai_media_get_video_capabilities(&caps) == XIAOTAI_MEDIA_OK);
    assert(caps.up_mask == 0U && caps.down_mask == 0U && caps.duplex_mask == 0U);

    assert(xiaotai_hal_init() == XIAOTAI_OK);

    /* 2. Hardware decoder NOT_SUPPORTED -> down_mask == 0, graceful degradation to uplink-only. */
    atomic_store(&s_hw_supported, false);
    assert(xiaotai_media_get_video_capabilities(&caps) == XIAOTAI_MEDIA_OK);
    assert(caps.up_mask == (1U << XIAOTAI_VIDEO_MJPEG));
    assert(caps.down_mask == 0U && caps.duplex_mask == 0U);

    /* Recv-only without decoder -> UNSUPPORTED. */
    xiaotai_media_config_t recv_only = {.down_video = XIAOTAI_VIDEO_MJPEG};
    assert(xiaotai_media_prepare(1U, &recv_only) == XIAOTAI_MEDIA_UNSUPPORTED);

    /* Duplex without decoder -> gracefully degrades to uplink-only (no crash, no teardown). */
    xiaotai_media_config_t duplex_cfg = {.video = XIAOTAI_VIDEO_MJPEG, .down_video = XIAOTAI_VIDEO_MJPEG};
    assert(xiaotai_media_prepare(2U, &duplex_cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(2U) == XIAOTAI_MEDIA_OK);
    xiaotai_media_frame_t pkt = {
        .format = XIAOTAI_FRAME_MJPEG, .data = k_valid_jpeg, .size = sizeof(k_valid_jpeg), .key = true};
    assert(xiaotai_media_submit(2U, &pkt) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_stop(2U, 0U) == XIAOTAI_MEDIA_OK);

    /* Query supported, open() returns NOT_SUPPORTED -> duplex still degrades gracefully. */
    atomic_store(&s_hw_supported, true);
    atomic_store(&s_open_err, XIAOTAI_ERR_NOT_SUPPORTED);
    assert(xiaotai_media_get_video_capabilities(&caps) == XIAOTAI_MEDIA_OK);
    assert(caps.down_mask == (1U << XIAOTAI_VIDEO_MJPEG));
    assert(caps.duplex_mask == (1U << (2U * (XIAOTAI_VIDEO_MJPEG - 1U) + XIAOTAI_VIDEO_MJPEG - 1U)));
    assert(xiaotai_media_prepare(3U, &duplex_cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(3U) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_submit(3U, &pkt) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_stop(3U, 0U) == XIAOTAI_MEDIA_OK);
    atomic_store(&s_open_err, XIAOTAI_OK);

    /* 3. Borrowed video frame source contract & full decode -> acquire -> release with swap_bytes. */
    assert(xiaotai_media_live_video_source_get(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_live_video_source_t src = {0};
    assert(xiaotai_media_live_video_source_get(&src) == XIAOTAI_OK);
    assert(src.acquire != NULL && src.release != NULL);
    xiaotai_live_video_frame_t vf = {.width = 99U};
    assert(!src.acquire(src.ctx, 0U, &vf) && vf.width == 99U);
    assert(!src.acquire(src.ctx, 0U, NULL));

    /* Display with SWAP_BYTES -> decoder opened with swap_bytes=true and reflected in frame. */
    s_disp_flags = XIAOTAI_DISPLAY_SWAP_BYTES;
    assert(xiaotai_media_prepare(4U, &recv_only) == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&s_last_open_swap) == true);
    assert(xiaotai_media_start(4U) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_submit(4U, &pkt) == XIAOTAI_FRAME_OK);
    assert(src.acquire(src.ctx, 0U, &vf));
    assert(vf.pixels != NULL && vf.width == 24U && vf.height == 20U && vf.stride_bytes == 64U);
    assert(vf.swap_bytes == true && vf.rotation_deg == 0U && vf.sequence != 0U && vf.token != NULL);
    /* Concurrent submit while borrowed returns AGAIN without disturbing active loan. */
    assert(xiaotai_media_submit(4U, &pkt) == XIAOTAI_FRAME_AGAIN);
    /* Second acquire while borrowed returns false. */
    xiaotai_live_video_frame_t vf2 = {.width = 77U};
    assert(!src.acquire(src.ctx, 0U, &vf2) && vf2.width == 77U);
    /* Wrong token release ignored; valid release frees borrow. */
    xiaotai_live_video_frame_t bad_vf = vf;
    bad_vf.token = (void *)(uintptr_t)0xDEADBEEFU;
    src.release(src.ctx, &bad_vf);
    assert(xiaotai_media_submit(4U, &pkt) == XIAOTAI_FRAME_AGAIN);
    src.release(src.ctx, &vf);
    /* Duplicate release is safe no-op. */
    src.release(src.ctx, &vf);
    /* Deduplication by last_sequence. */
    assert(!src.acquire(src.ctx, vf.sequence, &vf2) && vf2.width == 77U);
    assert(xiaotai_media_stop(4U, 0U) == XIAOTAI_MEDIA_OK);

    /* Display without SWAP_BYTES -> swap_bytes=false. */
    s_disp_flags = 0U;
    assert(xiaotai_media_prepare(5U, &recv_only) == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&s_last_open_swap) == false);
    assert(xiaotai_media_start(5U) == XIAOTAI_MEDIA_OK);

    /* 4. Odd stride rejected & immediately released (next valid frame succeeds without BUSY). */
    atomic_store(&s_odd_stride, true);
    assert(xiaotai_media_submit(5U, &pkt) == XIAOTAI_FRAME_FAILED);
    assert(!src.acquire(src.ctx, 0U, &vf2));
    atomic_store(&s_odd_stride, false);

    /* Backend decode error leaves no leak and next valid frame succeeds. */
    atomic_store(&s_decode_err, XIAOTAI_ERR_TIMEOUT);
    assert(xiaotai_media_submit(5U, &pkt) == XIAOTAI_FRAME_FAILED);
    atomic_store(&s_decode_err, XIAOTAI_OK);
    assert(xiaotai_media_submit(5U, &pkt) == XIAOTAI_FRAME_OK);
    assert(src.acquire(src.ctx, 0U, &vf) && vf.swap_bytes == false);
    src.release(src.ctx, &vf);

    /* 5. sequence wrap-around 0xFFFFFFFF -> 1U (skips 0). */
    media_hw_decoder_test_set_sequence(0xFFFFFFFEU);
    assert(xiaotai_media_submit(5U, &pkt) == XIAOTAI_FRAME_OK);
    assert(src.acquire(src.ctx, 0U, &vf) && vf.sequence == 0xFFFFFFFFU);
    src.release(src.ctx, &vf);

    assert(xiaotai_media_submit(5U, &pkt) == XIAOTAI_FRAME_OK);
    assert(src.acquire(src.ctx, 0xFFFFFFFFU, &vf) && vf.sequence == 1U);
    src.release(src.ctx, &vf);
    assert(!src.acquire(src.ctx, 1U, &vf2));

    assert(xiaotai_media_submit(5U, &pkt) == XIAOTAI_FRAME_OK);
    assert(src.acquire(src.ctx, 1U, &vf) && vf.sequence == 2U);
    src.release(src.ctx, &vf);

    /* 6. Slow-screen drop-oldest, keep-newest: 5 consecutive frames without acquire -> latest wins, 0 leaks. */
    for (uint8_t tag = 0x10U; tag <= 0x14U; ++tag) {
        uint8_t tagged_jpeg[sizeof(k_valid_jpeg)];
        memcpy(tagged_jpeg, k_valid_jpeg, sizeof(tagged_jpeg));
        tagged_jpeg[2] = tag;
        xiaotai_media_frame_t tpkt = {
            .format = XIAOTAI_FRAME_MJPEG, .data = tagged_jpeg, .size = sizeof(tagged_jpeg), .key = true};
        assert(xiaotai_media_submit(5U, &tpkt) == XIAOTAI_FRAME_OK);
    }
    assert(src.acquire(src.ctx, 0U, &vf));
    assert(vf.pixels[0] == 0x14U && vf.sequence == 7U);
    src.release(src.ctx, &vf);
    assert(xiaotai_media_stop(5U, 0U) == XIAOTAI_MEDIA_OK);

    /* 7. Deterministic close-during-borrow wait: close() blocks unlocked until release() returns. */
    assert(xiaotai_media_prepare(6U, &recv_only) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(6U) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_submit(6U, &pkt) == XIAOTAI_FRAME_OK);

    ui_stress_ctx_t gated = {.src = src, .gated_mode = true};
    atomic_store(&gated.stop, false);
    atomic_store(&gated.hold_entered, false);
    atomic_store(&gated.release_gate, false);
    pthread_t ui_th;
    assert(pthread_create(&ui_th, NULL, ui_borrow_thread, &gated) == 0);
    while (!atomic_load(&gated.hold_entered)) xiaotai_delay_ms(1U);

    stop_ctx_t sctx = {.gen = 6U};
    atomic_store(&sctx.done, false);
    pthread_t stop_th;
    assert(pthread_create(&stop_th, NULL, stop_thread, &sctx) == 0);
    xiaotai_delay_ms(15U);
    /* Close MUST still be waiting while UI holds the borrowed frame! */
    assert(!atomic_load(&sctx.done));
    assert(atomic_load(&s_close_while_ui_held) == 0U);
    /* Release the frame -> stop completes cleanly with zero UAF / zero deadlock. */
    atomic_store(&gated.release_gate, true);
    assert(pthread_join(ui_th, NULL) == 0);
    assert(pthread_join(stop_th, NULL) == 0);
    assert(sctx.rc == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&s_close_while_ui_held) == 0U);

    /* 8. Multi-threaded concurrent borrow + repeated stop/reopen stress (20 cycles). */
    ui_stress_ctx_t stress = {.src = src, .gated_mode = false};
    atomic_store(&stress.stop, false);
    atomic_store(&stress.acquired, 0U);
    atomic_store(&stress.checksum, 0U);
    assert(pthread_create(&ui_th, NULL, ui_borrow_thread, &stress) == 0);

    for (uint64_t g = 10U; g < 30U; ++g) {
        assert(xiaotai_media_prepare(g, &recv_only) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);
        for (unsigned k = 0U; k < 6U; ++k) {
            xiaotai_frame_result_t r = xiaotai_media_submit(g, &pkt);
            assert(r == XIAOTAI_FRAME_OK || r == XIAOTAI_FRAME_AGAIN);
            xiaotai_delay_ms(1U);
        }
        assert(xiaotai_media_stop(g, 0U) == XIAOTAI_MEDIA_OK);
    }
    atomic_store(&stress.stop, true);
    assert(pthread_join(ui_th, NULL) == 0);
    assert(atomic_load(&stress.acquired) > 0U);
    assert(atomic_load(&s_close_while_ui_held) == 0U);
    assert(atomic_load(&s_open_calls) == atomic_load(&s_close_calls));

    /* 9. Ping-pong double-buffered downlink: submit while UI holds slot 0 NEVER drops AGAIN
     *    and never disturbs slot 0 pixels; drop_overwritten counts ONLY unconsumed overwrites,
     *    never reuse of already-consumed slots (tested in both 2-slot and 1-slot modes). */
    atomic_store(&s_hw_max_output_buffers, 2U);
    assert(xiaotai_media_prepare(40U, &recv_only) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(40U) == XIAOTAI_MEDIA_OK);

    uint8_t pp_jpeg[sizeof(k_valid_jpeg)];
    memcpy(pp_jpeg, k_valid_jpeg, sizeof(pp_jpeg));
    xiaotai_media_frame_t pp_pkt = {
        .format = XIAOTAI_FRAME_MJPEG, .data = pp_jpeg, .size = sizeof(pp_jpeg), .key = true,
    };

    uint32_t stat_rx = 0U, stat_dec = 0U, stat_again = 0U, stat_overwritten = 0U;

    /* Normal steady-state consumption across >2 frames (reusing both slots after acquire):
     * drop_overwritten MUST stay 0. */
    uint32_t last_pp_seq = 0U;
    for (uint8_t tag = 0x20U; tag < 0x25U; ++tag) {
        pp_jpeg[2] = tag;
        assert(xiaotai_media_submit(40U, &pp_pkt) == XIAOTAI_FRAME_OK);
        assert(src.acquire(src.ctx, last_pp_seq, &vf));
        assert(vf.pixels[0] == tag);
        last_pp_seq = vf.sequence;
        src.release(src.ctx, &vf);
    }
    media_hw_decoder_test_get_stats(&stat_rx, &stat_dec, &stat_again, &stat_overwritten);
    assert(stat_rx == 5U && stat_dec == 5U && stat_again == 0U && stat_overwritten == 0U);

    /* UI holds slot A -> next submit decodes 0x32 into slot B (reusing consumed slot: still 0 overwritten). */
    pp_jpeg[2] = 0x31U;
    assert(xiaotai_media_submit(40U, &pp_pkt) == XIAOTAI_FRAME_OK);
    assert(src.acquire(src.ctx, last_pp_seq, &vf));
    assert(vf.pixels[0] == 0x31U);

    pp_jpeg[2] = 0x32U;
    assert(xiaotai_media_submit(40U, &pp_pkt) == XIAOTAI_FRAME_OK);
    assert(vf.pixels[0] == 0x31U); /* held slot untouched */
    media_hw_decoder_test_get_stats(&stat_rx, &stat_dec, &stat_again, &stat_overwritten);
    assert(stat_again == 0U && stat_overwritten == 0U);

    /* Another frame arrives while UI still holds slot A -> overwrites unconsumed 0x32 with 0x33 (+1). */
    pp_jpeg[2] = 0x33U;
    assert(xiaotai_media_submit(40U, &pp_pkt) == XIAOTAI_FRAME_OK);
    assert(vf.pixels[0] == 0x31U); /* held slot STILL untouched */
    media_hw_decoder_test_get_stats(&stat_rx, &stat_dec, &stat_again, &stat_overwritten);
    assert(stat_again == 0U && stat_overwritten == 1U);

    src.release(src.ctx, &vf);
    assert(src.acquire(src.ctx, vf.sequence, &vf2));
    assert(vf2.pixels[0] == 0x33U && vf2.pixels != vf.pixels);
    last_pp_seq = vf2.sequence;
    src.release(src.ctx, &vf2);

    /* Two consecutive unconsumed frames followed by a third -> overwrites oldest unconsumed (+1). */
    pp_jpeg[2] = 0x34U;
    assert(xiaotai_media_submit(40U, &pp_pkt) == XIAOTAI_FRAME_OK); /* reuses consumed slot: +0 */
    pp_jpeg[2] = 0x35U;
    assert(xiaotai_media_submit(40U, &pp_pkt) == XIAOTAI_FRAME_OK); /* reuses consumed slot: +0 */
    media_hw_decoder_test_get_stats(&stat_rx, &stat_dec, &stat_again, &stat_overwritten);
    assert(stat_overwritten == 1U);
    pp_jpeg[2] = 0x36U;
    assert(xiaotai_media_submit(40U, &pp_pkt) == XIAOTAI_FRAME_OK); /* overwrites unconsumed 0x34: +1 */
    media_hw_decoder_test_get_stats(&stat_rx, &stat_dec, &stat_again, &stat_overwritten);
    assert(stat_overwritten == 2U);
    assert(src.acquire(src.ctx, last_pp_seq, &vf));
    assert(vf.pixels[0] == 0x36U);
    src.release(src.ctx, &vf);
    assert(xiaotai_media_stop(40U, 0U) == XIAOTAI_MEDIA_OK);

    /* Single-slot mode: consumed slot reuse MUST NOT increment drop_overwritten; unconsumed overwrite MUST. */
    atomic_store(&s_hw_max_output_buffers, 1U);
    assert(xiaotai_media_prepare(41U, &recv_only) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(41U) == XIAOTAI_MEDIA_OK);
    pp_jpeg[2] = 0x41U;
    assert(xiaotai_media_submit(41U, &pp_pkt) == XIAOTAI_FRAME_OK);
    assert(src.acquire(src.ctx, 0U, &vf));
    src.release(src.ctx, &vf);
    pp_jpeg[2] = 0x42U;
    assert(xiaotai_media_submit(41U, &pp_pkt) == XIAOTAI_FRAME_OK); /* consumed slot reused -> +0 */
    media_hw_decoder_test_get_stats(&stat_rx, &stat_dec, &stat_again, &stat_overwritten);
    assert(stat_overwritten == 0U);
    pp_jpeg[2] = 0x43U;
    assert(xiaotai_media_submit(41U, &pp_pkt) == XIAOTAI_FRAME_OK); /* unconsumed 0x42 overwritten -> +1 */
    media_hw_decoder_test_get_stats(&stat_rx, &stat_dec, &stat_again, &stat_overwritten);
    assert(stat_overwritten == 1U);
    assert(xiaotai_media_stop(41U, 0U) == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&s_open_calls) == atomic_load(&s_close_calls));

    /* 10. P1-4: Deterministic stop-during-in-flight-decode cancellation fence.
     *     hw_dec_submit() MUST complete xiaotai_hal_video_decoder_release() BEFORE
     *     clearing decoding=false so hw_dec_close() never overtakes release and
     *     triggers HAL close BUSY / handle+PSRAM leak. */
    atomic_store(&s_hw_max_output_buffers, 2U);
    for (uint64_t g = 60U; g < 75U; ++g) {
        assert(xiaotai_media_prepare(g, &recv_only) == XIAOTAI_MEDIA_OK);
        assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);
        atomic_store(&s_decode_gate_entered, false);
        atomic_store(&s_decode_gate_release, false);
        atomic_store(&s_decode_gate_enable, true);

        submit_ctx_t sub_ctx = {.gen = g, .pkt = &pp_pkt, .rc = XIAOTAI_FRAME_OK};
        pthread_t sub_th;
        assert(pthread_create(&sub_th, NULL, submit_thread, &sub_ctx) == 0);
        while (!atomic_load(&s_decode_gate_entered)) xiaotai_delay_ms(1U);

        stop_ctx_t stop_ctx2 = {.gen = g};
        atomic_store(&stop_ctx2.done, false);
        pthread_t stop_th2;
        assert(pthread_create(&stop_th2, NULL, stop_thread, &stop_ctx2) == 0);
        xiaotai_delay_ms(10U);
        /* Stop MUST still be blocked while decode is in flight! */
        assert(!atomic_load(&stop_ctx2.done));

        /* Release decode -> submit returns INACTIVE after releasing HAL loan BEFORE
         * clearing decoding=false -> stop completes with OK and zero HAL close BUSY! */
        atomic_store(&s_decode_gate_release, true);
        assert(pthread_join(sub_th, NULL) == 0);
        assert(pthread_join(stop_th2, NULL) == 0);
        atomic_store(&s_decode_gate_enable, false);
        assert(sub_ctx.rc == XIAOTAI_FRAME_INACTIVE);
        assert(stop_ctx2.rc == XIAOTAI_MEDIA_OK);
    }
    assert(atomic_load(&s_open_calls) == atomic_load(&s_close_calls));

    printf("core_media_video_decoder: PASS (acquired=%u opens=%u closes=%u)\n",
           atomic_load(&stress.acquired), atomic_load(&s_open_calls), atomic_load(&s_close_calls));
    return 0;
}
