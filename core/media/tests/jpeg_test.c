// SPDX-License-Identifier: MIT
#include "camera_fixture.h"
#include "video_test_check.h"
#include "../src/encoder.h"
#include "xiaotai/hal_video_decoder.h"
#include "xiaotai/hal_video_encoder.h"
#include <stdatomic.h>
#include <string.h>

/* ---- Mock HAL video encoder & decoder for YUV420_PAIRED -> MJPEG tests ---- */
static bool g_mock_hw_enabled;
static bool g_mock_h264_avail;
static bool g_mock_jpeg_avail;
static bool g_mock_dec_avail;
static uint32_t g_mock_jpeg_input_formats = XIAOTAI_CAMERA_YUV422 | XIAOTAI_CAMERA_YUV420_PAIRED;
static uint16_t g_mock_jpeg_max_w = 1920U;
static uint16_t g_mock_jpeg_max_h = 1080U;
static int g_mock_enc_fail_nomem;

static xiaotai_hal_video_encoder_config_t g_enc_open_cfgs[4];
static unsigned g_enc_open_attempts;
static unsigned g_enc_opens;
static unsigned g_enc_closes;
static atomic_uint g_enc_calls;
static atomic_uint g_enc_releases;
static int g_enc_handle_token;
static bool g_enc_loan_active;
static xiaotai_hal_video_packet_t g_enc_loan_snap;
static uint16_t g_enc_cap_w, g_enc_cap_h, g_enc_cap_rows;
static size_t g_enc_cap_size;
static bool g_enc_cap_aligned_16;
static uint8_t g_enc_cap_frame[640U * 480U * 3U / 2U];
static int64_t g_enc_stamps[4];
static unsigned g_enc_stamp_count;
static unsigned g_encode_delay_ms;

static unsigned g_dec_opens;
static unsigned g_dec_closes;
static atomic_uint g_dec_calls;
static atomic_uint g_dec_releases;
static int g_dec_handle_token;
static bool g_dec_loan_active;
static uint8_t g_dec_rgb565[320U * 240U * 2U];

static const uint8_t g_mock_h264_key[] = {0, 0, 0, 1, 0x67, 66, 0, 30, 0x80, 0, 0, 1, 0x68, 1, 0x80, 0, 0, 1, 0x65, 0x80};

xiaotai_err_t xiaotai_hal_video_encoder_query(xiaotai_codec_t codec, xiaotai_hal_video_encoder_caps_t *caps)
{
    if (!caps) return XIAOTAI_ERR_INVALID_ARG;
    *caps = (xiaotai_hal_video_encoder_caps_t){0};
    if (!g_mock_hw_enabled) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (codec == XIAOTAI_CODEC_H264 && g_mock_h264_avail) {
        *caps = (xiaotai_hal_video_encoder_caps_t){XIAOTAI_CAMERA_YUV420_PAIRED, 1920U, 2032U, 255U};
        return XIAOTAI_OK;
    }
    if (codec == XIAOTAI_CODEC_JPEG && g_mock_jpeg_avail) {
        *caps = (xiaotai_hal_video_encoder_caps_t){g_mock_jpeg_input_formats, g_mock_jpeg_max_w, g_mock_jpeg_max_h, 0U};
        return XIAOTAI_OK;
    }
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_hal_video_encoder_open(const xiaotai_hal_video_encoder_config_t *config,
                                             xiaotai_hal_video_encoder_t **out)
{
    if (!config || !out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    xiaotai_hal_video_encoder_caps_t caps;
    xiaotai_err_t err = xiaotai_hal_video_encoder_query(config->codec, &caps);
    if (err != XIAOTAI_OK) return err;
    if ((caps.input_formats & config->input.format) == 0U ||
        config->input.width > caps.max_width || config->input.height > caps.max_height) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (g_enc_open_attempts < 4U) g_enc_open_cfgs[g_enc_open_attempts] = *config;
    ++g_enc_open_attempts;
    if (g_mock_enc_fail_nomem > 0) {
        --g_mock_enc_fail_nomem;
        return XIAOTAI_ERR_NO_MEM;
    }
    ++g_enc_opens;
    *out = (xiaotai_hal_video_encoder_t *)&g_enc_handle_token;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_encoder_encode(xiaotai_hal_video_encoder_t *encoder,
                                               const xiaotai_camera_frame_t *frame, bool force_key,
                                               xiaotai_hal_video_packet_t *packet)
{
    (void)force_key;
    assert((void *)encoder == &g_enc_handle_token && frame && frame->data && packet);
    assert(!g_enc_loan_active);
    const xiaotai_hal_video_encoder_config_t *cfg = &g_enc_open_cfgs[g_enc_open_attempts - 1U];
    assert(frame->width == cfg->input.width && frame->height == cfg->input.height &&
           frame->format == cfg->input.format && frame->rows == cfg->rows);
    g_enc_cap_w = frame->width;
    g_enc_cap_h = frame->height;
    g_enc_cap_rows = frame->rows;
    g_enc_cap_size = frame->size;
    g_enc_cap_aligned_16 = (((uintptr_t)frame->data & 15U) == 0U);
    if (frame->size <= sizeof g_enc_cap_frame) {
        memcpy(g_enc_cap_frame, frame->data, frame->size);
    }
    if (g_enc_stamp_count < 4U) g_enc_stamps[g_enc_stamp_count++] = xiaotai_time_us();
    if (g_encode_delay_ms) xiaotai_delay_ms(g_encode_delay_ms);
    atomic_fetch_add(&g_enc_calls, 1U);
    const bool is_h264 = (cfg->codec == XIAOTAI_CODEC_H264);
    *packet = (xiaotai_hal_video_packet_t){
        .data = is_h264 ? g_mock_h264_key : jpeg,
        .size = is_h264 ? sizeof g_mock_h264_key : sizeof jpeg,
        .timestamp_ms = (uint32_t)(frame->captured_us / 1000LL),
        .encode_us = 100U,
        .key = true,
        .release_ctx = (void *)0x1234U,
    };
    g_enc_loan_snap = *packet;
    g_enc_loan_active = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_encoder_release(xiaotai_hal_video_encoder_t *encoder,
                                                xiaotai_hal_video_packet_t *packet)
{
    assert((void *)encoder == &g_enc_handle_token && packet);
    assert(g_enc_loan_active && packet->release_ctx == g_enc_loan_snap.release_ctx);
    g_enc_loan_active = false;
    *packet = (xiaotai_hal_video_packet_t){0};
    atomic_fetch_add(&g_enc_releases, 1U);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_encoder_close(xiaotai_hal_video_encoder_t *encoder)
{
    assert((void *)encoder == &g_enc_handle_token && !g_enc_loan_active);
    ++g_enc_closes;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_decoder_query(xiaotai_codec_t codec, xiaotai_hal_video_decoder_caps_t *caps)
{
    if (!caps) return XIAOTAI_ERR_INVALID_ARG;
    *caps = (xiaotai_hal_video_decoder_caps_t){0};
    if (!g_mock_hw_enabled || !g_mock_dec_avail || codec != XIAOTAI_CODEC_JPEG) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    *caps = (xiaotai_hal_video_decoder_caps_t){
        .output_pixels = 1U << (unsigned)XIAOTAI_PIXEL_RGB565,
        .max_width = 800U,
        .max_height = 480U,
        .max_pixels = 800U * 480U,
        .dim_align = 16U,
        .supports_swap_bytes = true,
    };
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_decoder_open(const xiaotai_hal_video_decoder_config_t *config,
                                             xiaotai_hal_video_decoder_t **out)
{
    if (!config || !out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!g_mock_hw_enabled || !g_mock_dec_avail || config->codec != XIAOTAI_CODEC_JPEG) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    ++g_dec_opens;
    *out = (xiaotai_hal_video_decoder_t *)&g_dec_handle_token;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_decoder_decode(xiaotai_hal_video_decoder_t *decoder,
                                               const uint8_t *bitstream, size_t size,
                                               xiaotai_hal_video_frame_t *frame)
{
    assert((void *)decoder == &g_dec_handle_token && bitstream && size > 0U && frame);
    assert(!g_dec_loan_active);
    atomic_fetch_add(&g_dec_calls, 1U);
    *frame = (xiaotai_hal_video_frame_t){
        .data = g_dec_rgb565,
        .size = sizeof g_dec_rgb565,
        .width = 320U,
        .height = 240U,
        .padded_width = 320U,
        .padded_height = 240U,
        .stride_bytes = 640U,
        .pixel = XIAOTAI_PIXEL_RGB565,
        .swap_bytes = false,
        .decode_us = 100U,
        .release_ctx = (void *)0x5678U,
    };
    g_dec_loan_active = true;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_decoder_release(xiaotai_hal_video_decoder_t *decoder,
                                                xiaotai_hal_video_frame_t *frame)
{
    assert((void *)decoder == &g_dec_handle_token && frame && g_dec_loan_active);
    g_dec_loan_active = false;
    *frame = (xiaotai_hal_video_frame_t){0};
    atomic_fetch_add(&g_dec_releases, 1U);
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_video_decoder_close(xiaotai_hal_video_decoder_t *decoder)
{
    assert((void *)decoder == &g_dec_handle_token && !g_dec_loan_active);
    ++g_dec_closes;
    return XIAOTAI_OK;
}

static void reset_mock_hw(void)
{
    memset(g_enc_open_cfgs, 0, sizeof g_enc_open_cfgs);
    g_enc_open_attempts = 0U;
    g_enc_opens = 0U;
    g_enc_closes = 0U;
    atomic_store(&g_enc_calls, 0U);
    atomic_store(&g_enc_releases, 0U);
    g_enc_loan_active = false;
    g_enc_cap_w = g_enc_cap_h = g_enc_cap_rows = 0U;
    g_enc_cap_size = 0U;
    g_enc_cap_aligned_16 = false;
    g_enc_stamp_count = 0U;
    g_encode_delay_ms = 0U;
    g_mock_enc_fail_nomem = 0;
    g_dec_opens = 0U;
    g_dec_closes = 0U;
    atomic_store(&g_dec_calls, 0U);
    atomic_store(&g_dec_releases, 0U);
    g_dec_loan_active = false;
}

static _Alignas(16) uint8_t g_src_1280x960[1280U * 960U * 3U / 2U];

static void fill_ouyy_evyy_1280x960(void)
{
    const size_t stride = (1280U * 3U) / 2U;
    for (uint16_t y = 0U; y < 960U; ++y) {
        uint8_t *row = g_src_1280x960 + (size_t)y * stride;
        const bool is_u = (y & 1U) == 0U;
        for (uint16_t p = 0U; p < 640U; ++p) {
            const uint16_t x0 = (uint16_t)(p * 2U);
            const uint16_t x1 = (uint16_t)(x0 + 1U);
            row[(size_t)p * 3U + 0U] = is_u ? (uint8_t)((32U + p * 7U + (y / 2U) * 11U) & 0xFFU)
                                            : (uint8_t)((128U + p * 5U + (y / 2U) * 13U) & 0xFFU);
            row[(size_t)p * 3U + 1U] = (uint8_t)((16U + x0 * 3U + y * 5U) & 0xFFU);
            row[(size_t)p * 3U + 2U] = (uint8_t)((16U + x1 * 3U + y * 5U) & 0xFFU);
        }
    }
}

static uint8_t ref_y(uint16_t x, uint16_t y)
{
    const size_t stride = (1280U * 3U) / 2U;
    return g_src_1280x960[(size_t)y * stride + (size_t)(x / 2U) * 3U + 1U + (x & 1U)];
}

static uint8_t ref_chroma(uint16_t pair_x, uint16_t row_y)
{
    const size_t stride = (1280U * 3U) / 2U;
    return g_src_1280x960[(size_t)row_y * stride + (size_t)pair_x * 3U];
}

static void verify_mjpeg_downscale_2x(void)
{
    const size_t dst_stride = (640U * 3U) / 2U;
    assert(g_enc_cap_w == 640U && g_enc_cap_h == 480U && g_enc_cap_rows == 480U);
    assert(g_enc_cap_aligned_16 && g_enc_cap_size == dst_stride * 480U);
    for (uint16_t dy = 0U; dy < 480U; ++dy) {
        const uint8_t *drow = g_enc_cap_frame + (size_t)dy * dst_stride;
        const bool is_u = (dy & 1U) == 0U;
        const uint16_t br = (uint16_t)(dy / 2U);
        for (uint16_t dp = 0U; dp < 320U; ++dp) {
            const uint16_t sr0 = (uint16_t)(br * 4U + (is_u ? 0U : 1U));
            const uint16_t sr1 = (uint16_t)(sr0 + 2U);
            const unsigned exp_c = ((unsigned)ref_chroma((uint16_t)(dp * 2U), sr0) +
                                    (unsigned)ref_chroma((uint16_t)(dp * 2U + 1U), sr0) +
                                    (unsigned)ref_chroma((uint16_t)(dp * 2U), sr1) +
                                    (unsigned)ref_chroma((uint16_t)(dp * 2U + 1U), sr1) + 2U) >> 2U;
            assert(drow[(size_t)dp * 3U + 0U] == (uint8_t)exp_c);
            for (uint16_t k = 0U; k < 2U; ++k) {
                const uint16_t sx = (uint16_t)((dp * 2U + k) * 2U);
                const uint16_t sy = (uint16_t)(dy * 2U);
                const unsigned exp_y = ((unsigned)ref_y(sx, sy) + (unsigned)ref_y((uint16_t)(sx + 1U), sy) +
                                        (unsigned)ref_y(sx, (uint16_t)(sy + 1U)) +
                                        (unsigned)ref_y((uint16_t)(sx + 1U), (uint16_t)(sy + 1U)) + 2U) >> 2U;
                assert(drow[(size_t)dp * 3U + 1U + k] == (uint8_t)exp_y);
            }
        }
    }
}

static void verify_mjpeg_downscale_4x(void)
{
    const size_t dst_stride = (320U * 3U) / 2U;
    assert(g_enc_cap_w == 320U && g_enc_cap_h == 240U && g_enc_cap_rows == 240U);
    assert(g_enc_cap_aligned_16 && g_enc_cap_size == dst_stride * 240U);
    for (uint16_t dy = 0U; dy < 240U; ++dy) {
        const uint8_t *drow = g_enc_cap_frame + (size_t)dy * dst_stride;
        const bool is_u = (dy & 1U) == 0U;
        const uint16_t br = (uint16_t)(dy / 2U);
        for (uint16_t dp = 0U; dp < 160U; ++dp) {
            unsigned sum_c = 0U;
            for (uint16_t ry = 0U; ry < 4U; ++ry) {
                const uint16_t sr = (uint16_t)(br * 8U + ry * 2U + (is_u ? 0U : 1U));
                for (uint16_t rx = 0U; rx < 4U; ++rx) {
                    sum_c += ref_chroma((uint16_t)(dp * 4U + rx), sr);
                }
            }
            assert(drow[(size_t)dp * 3U + 0U] == (uint8_t)((sum_c + 8U) >> 4U));
            for (uint16_t k = 0U; k < 2U; ++k) {
                unsigned sum_y = 0U;
                const uint16_t sx0 = (uint16_t)((dp * 2U + k) * 4U);
                const uint16_t sy0 = (uint16_t)(dy * 4U);
                for (uint16_t ry = 0U; ry < 4U; ++ry) {
                    for (uint16_t rx = 0U; rx < 4U; ++rx) {
                        sum_y += ref_y((uint16_t)(sx0 + rx), (uint16_t)(sy0 + ry));
                    }
                }
                assert(drow[(size_t)dp * 3U + 1U + k] == (uint8_t)((sum_y + 8U) >> 4U));
            }
        }
    }
}

static xiaotai_err_t fill_yuv420_320x240(xiaotai_camera_frame_t *frame)
{
    frame->rows = 240U;
    frame->size = 320U * 240U * 3U / 2U;
    return XIAOTAI_OK;
}

static xiaotai_frame_result_t accept_mjpeg_duplex(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    assert(f && f->format == XIAOTAI_FRAME_MJPEG && f->key && f->data == jpeg && f->size == sizeof jpeg);
    return XIAOTAI_FRAME_OK;
}

static void test_yuv420_paired_mjpeg_reuse_and_duplex(void)
{
    /* 1. Capabilities: 1280x960 YUV420_PAIRED camera + H.264 & JPEG encoders + JPEG decoder.
     *    up_mask = H264|MJPEG, down_mask = MJPEG, duplex_mask = 0x0A, preferred = H264,
     *    and up_width/up_height stay 1280x960 without being overwritten by iteration 2. */
    g_mock_hw_enabled = true;
    g_mock_h264_avail = true;
    g_mock_jpeg_avail = true;
    g_mock_dec_avail = true;
    g_mock_jpeg_input_formats = XIAOTAI_CAMERA_YUV422 | XIAOTAI_CAMERA_YUV420_PAIRED;
    g_mock_jpeg_max_w = 1920U;
    g_mock_jpeg_max_h = 1080U;
    reset_mock_hw();

    camera_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV420_PAIRED,
        .max_width = 1280U,
        .max_height = 960U,
        .row_align = 16U,
        .max_fps = 30U,
        .rotation = 3U,
    };
    xiaotai_media_video_capabilities_t caps = {0};
    assert(xiaotai_media_get_video_capabilities(&caps) == XIAOTAI_MEDIA_OK);
    assert(caps.up_mask == ((1U << XIAOTAI_VIDEO_H264) | (1U << XIAOTAI_VIDEO_MJPEG)));
    assert(caps.down_mask == (1U << XIAOTAI_VIDEO_MJPEG));
    assert(caps.duplex_mask == 0x0AU);
    assert(caps.up_width == 1280U && caps.up_height == 960U && caps.up_rotation_deg == 270U);
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_H264);

    /* 2. prepare(MJPEG, MJPEG) on 1280x960 YUV420_PAIRED: opens JPEG encoder at 640x480
     *    (2x downscale), quality in [65..70], output_capacity <= 98304 & 128B aligned,
     *    concurrently with hardware JPEG decoder. */
    reset_mock_hw();
    xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_MJPEG, .down_video = XIAOTAI_VIDEO_MJPEG};
    assert(xiaotai_media_prepare(7, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_enc_open_attempts == 1U && g_enc_opens == 1U && g_dec_opens == 1U);
    assert(g_enc_open_cfgs[0].codec == XIAOTAI_CODEC_JPEG);
    assert(g_enc_open_cfgs[0].input.format == XIAOTAI_CAMERA_YUV420_PAIRED);
    assert(g_enc_open_cfgs[0].input.width == 640U && g_enc_open_cfgs[0].input.height == 480U);
    assert(g_enc_open_cfgs[0].rows == 480U);
    assert(g_enc_open_cfgs[0].quality == 68U);
    assert(g_enc_open_cfgs[0].output_capacity == 98304U && (g_enc_open_cfgs[0].output_capacity % 128U) == 0U);
    assert(g_enc_open_cfgs[0].bitrate_bps == 0U && g_enc_open_cfgs[0].key_interval == 0U &&
           g_enc_open_cfgs[0].min_qp == 0U && g_enc_open_cfgs[0].max_qp == 0U);
    assert(xiaotai_media_stop(7, 0) == XIAOTAI_MEDIA_OK);
    assert(g_enc_closes == 1U && g_dec_closes == 1U);

    /* 3. Low-memory NO_MEM fallback on 1280x960 YUV420_PAIRED -> MJPEG falls back to 4x (320x240). */
    reset_mock_hw();
    g_mock_enc_fail_nomem = 1;
    assert(xiaotai_media_prepare(8, &cfg) == XIAOTAI_MEDIA_OK);
    assert(g_enc_open_attempts == 2U && g_enc_opens == 1U && g_dec_opens == 1U);
    assert(g_enc_open_cfgs[0].input.width == 640U && g_enc_open_cfgs[0].input.height == 480U);
    assert(g_enc_open_cfgs[1].input.width == 320U && g_enc_open_cfgs[1].input.height == 240U);
    assert(g_enc_open_cfgs[1].rows == 240U);
    assert(g_enc_open_cfgs[1].quality == 68U);
    assert(g_enc_open_cfgs[1].output_capacity == 76800U && g_enc_open_cfgs[1].output_capacity <= 98304U &&
           (g_enc_open_cfgs[1].output_capacity % 128U) == 0U);
    assert(xiaotai_media_stop(8, 0) == XIAOTAI_MEDIA_OK);
    assert(g_enc_closes == 1U && g_dec_closes == 1U);

    /* 4. Bit-exact 2x (640x480) and 4x (320x240) downscale reuse via media_encoder_for(MJPEG). */
    fill_ouyy_evyy_1280x960();
    const media_encoder_ops_t *mjpeg_ops = media_encoder_for(XIAOTAI_VIDEO_MJPEG);
    assert(mjpeg_ops != NULL);
    const xiaotai_camera_mode_t src_mode = {1280U, 960U, XIAOTAI_CAMERA_YUV420_PAIRED, 30U};
    const xiaotai_camera_frame_t src_frame = {
        .data = g_src_1280x960,
        .size = sizeof g_src_1280x960,
        .width = 1280U,
        .height = 960U,
        .rows = 960U,
        .format = XIAOTAI_CAMERA_YUV420_PAIRED,
        .captured_us = 100000LL,
    };

    reset_mock_hw();
    media_encoder_t *enc = NULL;
    xiaotai_media_frame_t out_frame = {0};
    assert(mjpeg_ops->query(&src_mode, &camera_desc) == XIAOTAI_OK);
    assert(mjpeg_ops->open(&src_mode, &camera_desc, XIAOTAI_H264_LIVE, &enc) == XIAOTAI_OK && enc != NULL);
    assert(mjpeg_ops->encode(enc, &src_frame, true, &out_frame) == XIAOTAI_OK);
    assert(out_frame.format == XIAOTAI_FRAME_MJPEG && out_frame.key);
    verify_mjpeg_downscale_2x();
    assert(mjpeg_ops->release(enc, &out_frame) == XIAOTAI_OK);
    assert(mjpeg_ops->close(enc) == XIAOTAI_OK);
    assert(g_enc_opens == 1U && g_enc_closes == 1U && atomic_load(&g_enc_calls) == 1U &&
           atomic_load(&g_enc_releases) == 1U);

    reset_mock_hw();
    g_mock_enc_fail_nomem = 1;
    enc = NULL;
    assert(mjpeg_ops->open(&src_mode, &camera_desc, XIAOTAI_H264_LIVE, &enc) == XIAOTAI_OK && enc != NULL);
    assert(mjpeg_ops->encode(enc, &src_frame, true, &out_frame) == XIAOTAI_OK);
    assert(out_frame.format == XIAOTAI_FRAME_MJPEG && out_frame.key);
    verify_mjpeg_downscale_4x();
    assert(mjpeg_ops->release(enc, &out_frame) == XIAOTAI_OK);
    assert(mjpeg_ops->close(enc) == XIAOTAI_OK);
    assert(g_enc_opens == 1U && g_enc_closes == 1U && atomic_load(&g_enc_calls) == 1U &&
           atomic_load(&g_enc_releases) == 1U);

    /* 5. Concurrent duplex MJPEG encode + MJPEG decode + 125 ms (8 fps) pacing on YUV420_PAIRED. */
    reset_mock_hw();
    camera_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV420_PAIRED,
        .max_width = 320U,
        .max_height = 240U,
        .row_align = 16U,
        .max_fps = 30U,
    };
    on_camera_fill = fill_yuv420_320x240;
    use_camera_clock = true;
    assert(xiaotai_media_prepare(9, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(9) == XIAOTAI_MEDIA_OK);
    assert(poll_video(9, accept_mjpeg_duplex) == XIAOTAI_FRAME_OK);
    xiaotai_media_frame_t down_f = {XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 50U, true};
    assert(xiaotai_media_submit(9, &down_f) == XIAOTAI_FRAME_OK);
    assert(poll_video(9, accept_mjpeg_duplex) == XIAOTAI_FRAME_OK);
    assert(xiaotai_media_submit(9, &down_f) == XIAOTAI_FRAME_OK);
    assert(xiaotai_media_stop(9, 0) == XIAOTAI_MEDIA_OK);
    on_camera_fill = NULL;
    assert(g_enc_stamp_count >= 2U && g_enc_stamps[1] - g_enc_stamps[0] == 125000LL);
    assert(atomic_load(&g_enc_calls) >= 2U && atomic_load(&g_enc_calls) == atomic_load(&g_enc_releases));
    assert(atomic_load(&g_dec_calls) == 2U && atomic_load(&g_dec_releases) == 2U);
    assert(g_enc_opens == g_enc_closes && g_dec_opens == g_dec_closes);
    assert(borrowed == returned && opened == closed && !powered);

    /* 6. YUV422 MJPEG regression with multi-bit caps.input_formats = YUV422 | YUV420_PAIRED,
     *    plus pacing differentiation: live budget (8 or 12 fps) and duplex (8 fps). */
    reset_mock_hw();
    camera_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV422,
        .max_width = 320U,
        .max_height = 240U,
    };
    const xiaotai_media_config_t yuv422_live_cfg = {.video = XIAOTAI_VIDEO_MJPEG, .decode_audio = true};
    CHECK(xiaotai_media_prepare(10, &yuv422_live_cfg) == XIAOTAI_MEDIA_OK);
    CHECK(g_enc_open_cfgs[0].codec == XIAOTAI_CODEC_JPEG &&
           g_enc_open_cfgs[0].input.format == XIAOTAI_CAMERA_YUV422 &&
           g_enc_open_cfgs[0].input.width == 320U && g_enc_open_cfgs[0].input.height == 240U &&
           g_enc_open_cfgs[0].quality == 78U && g_enc_open_cfgs[0].output_capacity == 0U);
    assert(xiaotai_media_start(10) == XIAOTAI_MEDIA_OK);
    assert(poll_video(10, accept_mjpeg_duplex) == XIAOTAI_FRAME_OK);
    assert(poll_video(10, accept_mjpeg_duplex) == XIAOTAI_FRAME_OK);
    assert(xiaotai_media_stop(10, 0) == XIAOTAI_MEDIA_OK);
#if defined(XIAOTAI_MJPEG_VIEW_FPS) && XIAOTAI_MJPEG_VIEW_FPS == 12
    assert(g_enc_stamp_count >= 2U && g_enc_stamps[1] - g_enc_stamps[0] == 84000LL);
#else
    assert(g_enc_stamp_count >= 2U && g_enc_stamps[1] - g_enc_stamps[0] == 125000LL);
#endif
    assert(g_enc_opens == 1U && g_enc_closes == 1U);

    reset_mock_hw();
    g_encode_delay_ms = 65U;
    const xiaotai_media_config_t yuv422_duplex_cfg = {
        .video = XIAOTAI_VIDEO_MJPEG, .down_video = XIAOTAI_VIDEO_MJPEG, .decode_audio = true,
    };
    assert(xiaotai_media_prepare(11, &yuv422_duplex_cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(11) == XIAOTAI_MEDIA_OK);
    assert(poll_video(11, accept_mjpeg_duplex) == XIAOTAI_FRAME_OK);
    assert(poll_video(11, accept_mjpeg_duplex) == XIAOTAI_FRAME_OK);
    assert(poll_video(11, accept_mjpeg_duplex) == XIAOTAI_FRAME_OK);
    assert(xiaotai_media_stop(11, 0) == XIAOTAI_MEDIA_OK);
    use_camera_clock = false;
    assert(g_enc_stamp_count >= 3U && g_enc_stamps[1] - g_enc_stamps[0] == 125000LL);
    assert(g_enc_stamps[2] - g_enc_stamps[1] == 65000 + 63000);
    assert(g_enc_opens == 1U && g_enc_closes == 1U && g_dec_opens == 1U && g_dec_closes == 1U);

    /* A call that falls back to transmit-only video keeps the call budget. */
    reset_mock_hw();
    g_encode_delay_ms = 65U;
    g_mock_dec_avail = false;
    xiaotai_media_config_t call = yuv422_duplex_cfg;
    call.playback = true;
    use_camera_clock = true;
    assert(!xiaotai_media_prepare_profile(12, &call, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
    assert(!xiaotai_media_start(12));
    assert(!poll_video(12, accept_mjpeg_duplex) && !poll_video(12, accept_mjpeg_duplex));
    assert(poll_video(12, accept_mjpeg_duplex) == XIAOTAI_FRAME_OK);
    assert(!xiaotai_media_stop(12, 0));
    use_camera_clock = false;
    assert(!g_dec_opens && g_enc_stamp_count >= 3U && g_enc_stamps[1] - g_enc_stamps[0] == 125000LL);
    assert(g_enc_stamps[2] - g_enc_stamps[1] == 65000 + 63000);

    camera_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_JPEG | XIAOTAI_CAMERA_YUV422,
        .max_width = 2U,
        .max_height = 2U,
    };
    g_mock_hw_enabled = false;
}

static xiaotai_frame_result_t accept(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    assert(f->key);
    return XIAOTAI_FRAME_OK;
}
static xiaotai_frame_result_t check(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == 2 && f->key && f->format == XIAOTAI_FRAME_MJPEG);
    assert(f->timestamp_ms == 42 && f->data == jpeg && f->size == sizeof jpeg);
    assert(borrowed == returned + 1);
    return XIAOTAI_FRAME_FAILED;
}
int main(void)
{
    assert(!xiaotai_hal_init());
    xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(xiaotai_media_prepare(1, &cfg) == XIAOTAI_MEDIA_UNSUPPORTED);
    assert(xiaotai_media_request_key(1) == XIAOTAI_MEDIA_STATE);
    cfg.video = XIAOTAI_VIDEO_MJPEG;
    assert(!xiaotai_media_prepare(2, &cfg));
    assert(!xiaotai_media_enable_loopback(2, false, true));
    fail_open = true;
    assert(xiaotai_media_start(2) == XIAOTAI_MEDIA_IO);
    assert(opened == closed && !powered);
    fail_open = false;
    assert(!xiaotai_media_start(2));
    assert(poll_video(2, check) == XIAOTAI_FRAME_FAILED);
    xiaotai_media_frame_t f = {XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 42, false};
    assert(xiaotai_media_submit(2, &f) == XIAOTAI_FRAME_INVALID);
    f.key = true;
    assert(!xiaotai_media_submit(2, &f));
    assert(!xiaotai_media_stop(2, 0));
    assert(borrowed == returned && opened == closed && !powered);
    for (unsigned g = 3; g <= 6; g++) {
        assert(!xiaotai_media_prepare(g, &cfg));
        assert(!xiaotai_media_enable_loopback(g, false, true));
        assert(!xiaotai_media_start(g));
        if (g != 3) assert(!poll_video(g, accept));
        if (g == 4 || g == 6) assert(!xiaotai_media_submit(g, &f));
        if (g == 6) assert(!poll_video(g, accept));
        assert(!xiaotai_media_finalize_loopback(g));
        xiaotai_media_diagnostics_t d;
        assert(!xiaotai_media_get_diagnostics(g, &d));
        assert(d.video_loopback == (g == 3   ? XIAOTAI_LOOPBACK_UNTESTED
                                    : g == 4 ? XIAOTAI_LOOPBACK_PASS
                                             : XIAOTAI_LOOPBACK_FAIL));
        assert(!xiaotai_media_stop(g, 0));
    }
    test_yuv420_paired_mjpeg_reuse_and_duplex();

    unsigned attempts = opened;
    terminal_open = true;
    assert(!xiaotai_media_prepare(13, &cfg));
    assert(xiaotai_media_start(13) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_start(13) == XIAOTAI_MEDIA_IO);
    assert(opened == attempts + 1 && opened == closed && !powered);
    assert(!xiaotai_media_stop(13, 0));
    assert(xiaotai_media_prepare(14, &cfg) == XIAOTAI_MEDIA_IO);
}
