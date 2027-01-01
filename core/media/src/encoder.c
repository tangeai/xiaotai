// SPDX-License-Identifier: MIT
#include "encoder.h"

#if MEDIA_HAS_DEVICES
#include "xiaotai/hal_video_encoder.h"
#include "xiaotai/port/mem.h"
#include <stddef.h>
#include <stdint.h>

enum {
    MEDIA_H264_LIVE_MAX_WIDTH = 640U,
    MEDIA_H264_LIVE_MAX_HEIGHT = 480U,
    MEDIA_H264_VOIP_MAX_WIDTH = 320U,
    MEDIA_H264_VOIP_MAX_HEIGHT = 240U,
    MEDIA_H264_FALLBACK_WIDTH = 320U,
    MEDIA_H264_FALLBACK_HEIGHT = 240U,
    MEDIA_MJPEG_YUV420_MAX_WIDTH = 640U,
    MEDIA_MJPEG_YUV420_MAX_HEIGHT = 480U,
    MEDIA_MJPEG_YUV420_FALLBACK_WIDTH = 320U,
    MEDIA_MJPEG_YUV420_FALLBACK_HEIGHT = 240U,
    MEDIA_MJPEG_YUV420_QUALITY = 68U,
    MEDIA_MJPEG_YUV420_OUTPUT_CAP = 98304U, /* 96 KiB, 128-byte aligned (< 128 KiB video pool) */
    MEDIA_MJPEG_YUV422_QUALITY = 60U,
    MEDIA_YUV420_ALIGN_BYTES = 16U,
};

/* The single pipeline owns this slot from prepare until the camera worker
 * has joined. Keep the original loan descriptor at a stable address. */
struct media_encoder {
    xiaotai_hal_video_encoder_t *handle;
    xiaotai_hal_video_packet_t packet;
    xiaotai_frame_format_t format;
    uint8_t *scale_alloc;
    uint8_t *scale_buf;
    size_t scale_size;
    uint16_t src_w, src_h;
    uint16_t enc_w, enc_h, enc_rows;
    uint8_t scale;
};

/* Keep pending-close state across sessions so a BUSY close is retried before
 * opening a replacement, preventing HAL handle and scale_alloc leaks. */
static media_encoder_t encoder_slot;

static xiaotai_err_t close_encoder(media_encoder_t *e)
{
    if (!e || !e->handle) return XIAOTAI_OK;
    xiaotai_err_t err = xiaotai_hal_video_encoder_close(e->handle);
    if (err != XIAOTAI_ERR_BUSY) {
        xiaotai_mem_free(e->scale_alloc);
        *e = (media_encoder_t){0};
    }
    return err;
}

static unsigned input_rows(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc)
{
    const unsigned align = desc->row_align ? desc->row_align : 1U;
    return (mode->height + align - 1U) / align * align;
}

static bool can_scale_yuv420(uint16_t w, uint16_t h, uint8_t scale)
{
    if (scale != 1U && scale != 2U && scale != 4U) return false;
    if ((w % (16U * scale)) != 0U || (h % (2U * scale)) != 0U) return false;
    const unsigned dw = w / scale;
    const unsigned dh = h / scale;
    return dw >= 80U && dh >= 80U;
}

static uint8_t select_initial_yuv420_scale(uint16_t w, uint16_t h, uint16_t max_w, uint16_t max_h)
{
    if (w > max_w || h > max_h) {
        if (can_scale_yuv420(w, h, 2U) && (w / 2U) <= max_w && (h / 2U) <= max_h) return 2U;
        if (can_scale_yuv420(w, h, 4U) && (w / 4U) <= max_w && (h / 4U) <= max_h) return 4U;
        if (can_scale_yuv420(w, h, 2U)) return 2U;
    }
    return 1U;
}

static uint8_t select_initial_h264_scale(uint16_t w, uint16_t h, xiaotai_h264_profile_t profile)
{
    const uint16_t max_w = (profile == XIAOTAI_H264_VOIP) ? MEDIA_H264_VOIP_MAX_WIDTH : MEDIA_H264_LIVE_MAX_WIDTH;
    const uint16_t max_h = (profile == XIAOTAI_H264_VOIP) ? MEDIA_H264_VOIP_MAX_HEIGHT : MEDIA_H264_LIVE_MAX_HEIGHT;
    return select_initial_yuv420_scale(w, h, max_w, max_h);
}

static void fill_padding_rows(uint8_t *dst, uint16_t dst_w, uint16_t dst_h, uint16_t dst_rows)
{
    const size_t stride = ((size_t)dst_w * 3U) / 2U;
    for (uint16_t y = dst_h; y < dst_rows; ++y) {
        uint8_t *row = dst + (size_t)y * stride;
        for (size_t off = 0U; off < stride; off += 3U) {
            row[off + 0U] = 128U;
            row[off + 1U] = 16U;
            row[off + 2U] = 16U;
        }
    }
}

/* Portable 2x integer box-filter downscale for packed O_UYY_E_VYY (YUV420_PAIRED).
 * Even 0-based rows carry U Y Y triplets; odd 0-based rows carry V Y Y triplets.
 * Each output 2x2 pixel pair (2 rows x 1 triplet) averages a 4x4 source block
 * (4 rows x 2 triplets). */
static void downscale_ouyy_evyy_2x(const uint8_t *src, uint16_t src_w, uint8_t *dst, uint16_t dst_w, uint16_t dst_h,
                                   uint16_t dst_rows)
{
    const size_t src_stride = ((size_t)src_w * 3U) / 2U;
    const size_t dst_stride = ((size_t)dst_w * 3U) / 2U;
    const uint16_t dst_pairs = (uint16_t)(dst_w / 2U);

    for (uint16_t dr = 0U; dr < dst_h / 2U; ++dr) {
        const size_t sy = (size_t)dr * 4U;
        const uint8_t *r0 = src + (sy + 0U) * src_stride;
        const uint8_t *r1 = src + (sy + 1U) * src_stride;
        const uint8_t *r2 = src + (sy + 2U) * src_stride;
        const uint8_t *r3 = src + (sy + 3U) * src_stride;
        uint8_t *d0 = dst + ((size_t)dr * 2U + 0U) * dst_stride;
        uint8_t *d1 = dst + ((size_t)dr * 2U + 1U) * dst_stride;

        for (uint16_t dp = 0U; dp < dst_pairs; ++dp) {
            const size_t sp0 = (size_t)dp * 6U;
            const size_t sp1 = sp0 + 3U;
            const size_t doff = (size_t)dp * 3U;

            d0[doff + 0U] = (uint8_t)(((unsigned)r0[sp0] + r0[sp1] + r2[sp0] + r2[sp1] + 2U) >> 2U);
            d1[doff + 0U] = (uint8_t)(((unsigned)r1[sp0] + r1[sp1] + r3[sp0] + r3[sp1] + 2U) >> 2U);
            d0[doff + 1U] = (uint8_t)(((unsigned)r0[sp0 + 1U] + r0[sp0 + 2U] + r1[sp0 + 1U] + r1[sp0 + 2U] + 2U) >> 2U);
            d0[doff + 2U] = (uint8_t)(((unsigned)r0[sp1 + 1U] + r0[sp1 + 2U] + r1[sp1 + 1U] + r1[sp1 + 2U] + 2U) >> 2U);
            d1[doff + 1U] = (uint8_t)(((unsigned)r2[sp0 + 1U] + r2[sp0 + 2U] + r3[sp0 + 1U] + r3[sp0 + 2U] + 2U) >> 2U);
            d1[doff + 2U] = (uint8_t)(((unsigned)r2[sp1 + 1U] + r2[sp1 + 2U] + r3[sp1 + 1U] + r3[sp1 + 2U] + 2U) >> 2U);
        }
    }
    if (dst_rows > dst_h) fill_padding_rows(dst, dst_w, dst_h, dst_rows);
}

/* Portable 4x integer box-filter downscale for packed O_UYY_E_VYY (YUV420_PAIRED).
 * Each output 2x2 pixel pair averages an 8x8 source block (8 rows x 4 triplets). */
static void downscale_ouyy_evyy_4x(const uint8_t *src, uint16_t src_w, uint8_t *dst, uint16_t dst_w, uint16_t dst_h,
                                   uint16_t dst_rows)
{
    const size_t src_stride = ((size_t)src_w * 3U) / 2U;
    const size_t dst_stride = ((size_t)dst_w * 3U) / 2U;
    const uint16_t dst_pairs = (uint16_t)(dst_w / 2U);

    for (uint16_t dr = 0U; dr < dst_h / 2U; ++dr) {
        const size_t sy = (size_t)dr * 8U;
        const uint8_t *rows[8];
        for (unsigned k = 0U; k < 8U; ++k) rows[k] = src + (sy + k) * src_stride;
        uint8_t *d0 = dst + ((size_t)dr * 2U + 0U) * dst_stride;
        uint8_t *d1 = dst + ((size_t)dr * 2U + 1U) * dst_stride;

        for (uint16_t dp = 0U; dp < dst_pairs; ++dp) {
            const size_t sp = (size_t)dp * 12U;
            const size_t doff = (size_t)dp * 3U;
            unsigned sum_u = 0U, sum_v = 0U;
            unsigned sum_y00 = 0U, sum_y01 = 0U, sum_y10 = 0U, sum_y11 = 0U;

            for (unsigned r = 0U; r < 4U; ++r) {
                const uint8_t *ru = rows[r * 2U];
                const uint8_t *rv = rows[r * 2U + 1U];
                for (unsigned t = 0U; t < 4U; ++t) {
                    const size_t off = sp + (size_t)t * 3U;
                    sum_u += ru[off];
                    sum_v += rv[off];
                }
            }
            for (unsigned r = 0U; r < 4U; ++r) {
                const uint8_t *rt = rows[r];
                const uint8_t *rb = rows[r + 4U];
                sum_y00 += (unsigned)rt[sp + 1U] + rt[sp + 2U] + rt[sp + 4U] + rt[sp + 5U];
                sum_y01 += (unsigned)rt[sp + 7U] + rt[sp + 8U] + rt[sp + 10U] + rt[sp + 11U];
                sum_y10 += (unsigned)rb[sp + 1U] + rb[sp + 2U] + rb[sp + 4U] + rb[sp + 5U];
                sum_y11 += (unsigned)rb[sp + 7U] + rb[sp + 8U] + rb[sp + 10U] + rb[sp + 11U];
            }
            d0[doff + 0U] = (uint8_t)((sum_u + 8U) >> 4U);
            d1[doff + 0U] = (uint8_t)((sum_v + 8U) >> 4U);
            d0[doff + 1U] = (uint8_t)((sum_y00 + 8U) >> 4U);
            d0[doff + 2U] = (uint8_t)((sum_y01 + 8U) >> 4U);
            d1[doff + 1U] = (uint8_t)((sum_y10 + 8U) >> 4U);
            d1[doff + 2U] = (uint8_t)((sum_y11 + 8U) >> 4U);
        }
    }
    if (dst_rows > dst_h) fill_padding_rows(dst, dst_w, dst_h, dst_rows);
}

static void fill_h264_config(xiaotai_hal_video_encoder_config_t *cfg, const xiaotai_camera_mode_t *mode,
                             const xiaotai_camera_desc_t *desc, xiaotai_h264_profile_t profile, uint8_t scale,
                             bool fallback)
{
    const uint16_t enc_w = (uint16_t)(mode->width / scale);
    const uint16_t enc_h = (uint16_t)(mode->height / scale);
    const unsigned rows = (scale == 1U) ? input_rows(mode, desc) : ((enc_h + 15U) & ~15U);

    *cfg = (xiaotai_hal_video_encoder_config_t){
        .codec = XIAOTAI_CODEC_H264,
        .input =
            {
                .width = enc_w,
                .height = enc_h,
                .format = mode->format,
                .fps = mode->fps,
            },
        .rows = (uint16_t)rows,
        .full_range = (desc->flags & XIAOTAI_CAMERA_FULL_RANGE) != 0,
        .key_interval = 30U,
    };
    if (profile == XIAOTAI_H264_SELF_TEST) {
        if (!cfg->input.fps) cfg->input.fps = 30U;
        cfg->bitrate_bps = 2000000U;
        cfg->min_qp = 20U;
        cfg->max_qp = 40U;
    } else if (profile == XIAOTAI_H264_VOIP) {
        if (!cfg->input.fps || cfg->input.fps > 15U) cfg->input.fps = 15U;
        cfg->bitrate_bps = 200000U;
        cfg->min_qp = 30U;
        cfg->max_qp = 46U;
    } else if (fallback) {
        if (!cfg->input.fps || cfg->input.fps > 20U) cfg->input.fps = 20U;
        cfg->bitrate_bps = 200000U;
        cfg->min_qp = 30U;
        cfg->max_qp = 46U;
    } else {
        if (!cfg->input.fps || cfg->input.fps > 20U) cfg->input.fps = 20U;
        cfg->bitrate_bps = 800000U;
        cfg->min_qp = 30U;
        cfg->max_qp = 45U;
    }
}

static void fill_jpeg_yuv420_config(xiaotai_hal_video_encoder_config_t *cfg, const xiaotai_camera_mode_t *mode,
                                    const xiaotai_camera_desc_t *desc, uint8_t scale)
{
    const uint16_t enc_w = (uint16_t)(mode->width / scale);
    const uint16_t enc_h = (uint16_t)(mode->height / scale);
    const unsigned rows = (scale == 1U) ? input_rows(mode, desc) : ((enc_h + 15U) & ~15U);
    size_t cap = ((size_t)enc_w * (size_t)enc_h + 127U) & ~(size_t)127U;
    if (cap > MEDIA_MJPEG_YUV420_OUTPUT_CAP) cap = MEDIA_MJPEG_YUV420_OUTPUT_CAP;

    *cfg = (xiaotai_hal_video_encoder_config_t){
        .codec = XIAOTAI_CODEC_JPEG,
        .input =
            {
                .width = enc_w,
                .height = enc_h,
                .format = mode->format,
                .fps = mode->fps,
            },
        .rows = (uint16_t)rows,
        .full_range = (desc->flags & XIAOTAI_CAMERA_FULL_RANGE) != 0,
        .quality = MEDIA_MJPEG_YUV420_QUALITY,
        .output_capacity = cap,
    };
}

/* HAL query reports the envelope. Also enforce the raw layout constraints
 * of HAL open without reserving the encoder or any packet buffers. */
static xiaotai_err_t query_encoder(xiaotai_codec_t codec, const xiaotai_camera_mode_t *mode,
                                   const xiaotai_camera_desc_t *desc)
{
    if (codec != XIAOTAI_CODEC_H264 && codec != XIAOTAI_CODEC_JPEG) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_hal_video_encoder_caps_t caps;
    xiaotai_err_t err = xiaotai_hal_video_encoder_query(codec, &caps);
    if (err) return err;
    const unsigned rows = input_rows(mode, desc);
    if (!mode->width || !mode->height || !mode->format || (mode->format & (mode->format - 1U)) != 0U ||
        (caps.input_formats & mode->format) == 0U || (caps.max_fps && mode->fps > caps.max_fps) ||
        (desc->flags & XIAOTAI_CAMERA_FULL_RANGE) || rows > UINT16_MAX || (mode->height % 2U) != 0U)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (mode->format == XIAOTAI_CAMERA_YUV420_PAIRED) {
        const uint8_t scale =
            (codec == XIAOTAI_CODEC_H264)
                ? select_initial_h264_scale(mode->width, mode->height, XIAOTAI_H264_LIVE)
                : select_initial_yuv420_scale(mode->width, mode->height, MEDIA_MJPEG_YUV420_MAX_WIDTH,
                                              MEDIA_MJPEG_YUV420_MAX_HEIGHT);
        const unsigned enc_w = mode->width / scale;
        const unsigned enc_h = mode->height / scale;
        const unsigned enc_rows = (scale == 1U) ? rows : ((enc_h + 15U) & ~15U);
        if (enc_w > caps.max_width || enc_h > caps.max_height || enc_w < 80U || enc_h < 80U || (enc_w % 16U) != 0U ||
            (enc_h % 2U) != 0U || enc_rows > UINT16_MAX || rows != ((mode->height + 15U) & ~15U))
            return XIAOTAI_ERR_NOT_SUPPORTED;
    } else if (codec == XIAOTAI_CODEC_JPEG && mode->format == XIAOTAI_CAMERA_YUV422) {
        if (mode->width > caps.max_width || mode->height > caps.max_height || (mode->width % 2U) != 0U ||
            rows != mode->height)
            return XIAOTAI_ERR_NOT_SUPPORTED;
    } else {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t query_h264(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc)
{
    return query_encoder(XIAOTAI_CODEC_H264, mode, desc);
}

static xiaotai_err_t query_jpeg(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc)
{
    return query_encoder(XIAOTAI_CODEC_JPEG, mode, desc);
}

static xiaotai_err_t open_encoder(xiaotai_codec_t codec, const xiaotai_camera_mode_t *mode,
                                  const xiaotai_camera_desc_t *desc, xiaotai_h264_profile_t profile,
                                  media_encoder_t **out)
{
    if (codec != XIAOTAI_CODEC_H264 && codec != XIAOTAI_CODEC_JPEG) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (encoder_slot.handle) {
        xiaotai_err_t pending_err = close_encoder(&encoder_slot);
        if (pending_err) return pending_err;
    }
    const bool yuv420 = mode->format == XIAOTAI_CAMERA_YUV420_PAIRED;
    xiaotai_hal_video_encoder_config_t cfg = {0};
    xiaotai_hal_video_encoder_t *handle = NULL;
    uint8_t scale = 1U;
    xiaotai_err_t err;

    /* HAL open queries capability and validates the exact raw layout before
     * reserving any device buffers. For high-resolution YUV420_PAIRED sensors
     * (> 640x480), downscale 2x into an aligned BULK frame so hardware encoder
     * buffers stay bounded, and fall back one further 2x step (down to 320x240)
     * if open still reports NO_MEM. */
    if (codec == XIAOTAI_CODEC_H264) {
        if (!yuv420) return XIAOTAI_ERR_NOT_SUPPORTED;
        scale = select_initial_h264_scale(mode->width, mode->height, profile);
        fill_h264_config(&cfg, mode, desc, profile, scale, false);
        err = xiaotai_hal_video_encoder_open(&cfg, &handle);
        if (err == XIAOTAI_ERR_NO_MEM &&
            (cfg.input.width > MEDIA_H264_FALLBACK_WIDTH || cfg.input.height > MEDIA_H264_FALLBACK_HEIGHT)) {
            const uint8_t next_scale = (uint8_t)(scale * 2U);
            if (next_scale <= 4U && can_scale_yuv420(mode->width, mode->height, next_scale)) {
                scale = next_scale;
                fill_h264_config(&cfg, mode, desc, profile, scale, true);
                err = xiaotai_hal_video_encoder_open(&cfg, &handle);
            }
        }
    } else if (yuv420) {
        scale = select_initial_yuv420_scale(mode->width, mode->height, MEDIA_MJPEG_YUV420_MAX_WIDTH,
                                            MEDIA_MJPEG_YUV420_MAX_HEIGHT);
        fill_jpeg_yuv420_config(&cfg, mode, desc, scale);
        err = xiaotai_hal_video_encoder_open(&cfg, &handle);
        if (err == XIAOTAI_ERR_NO_MEM &&
            (cfg.input.width > MEDIA_MJPEG_YUV420_FALLBACK_WIDTH ||
             cfg.input.height > MEDIA_MJPEG_YUV420_FALLBACK_HEIGHT)) {
            const uint8_t next_scale = (uint8_t)(scale * 2U);
            if (next_scale <= 4U && can_scale_yuv420(mode->width, mode->height, next_scale)) {
                scale = next_scale;
                fill_jpeg_yuv420_config(&cfg, mode, desc, scale);
                err = xiaotai_hal_video_encoder_open(&cfg, &handle);
            }
        }
    } else if (mode->format == XIAOTAI_CAMERA_YUV422) {
        cfg = (xiaotai_hal_video_encoder_config_t){
            .codec = XIAOTAI_CODEC_JPEG,
            .input = *mode,
            .rows = (uint16_t)input_rows(mode, desc),
            .full_range = (desc->flags & XIAOTAI_CAMERA_FULL_RANGE) != 0,
            .quality = MEDIA_MJPEG_YUV422_QUALITY,
        };
        err = xiaotai_hal_video_encoder_open(&cfg, &handle);
    } else {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    if (err) return err;

    uint8_t *scale_alloc = NULL;
    uint8_t *scale_buf = NULL;
    size_t scale_size = 0U;
    if (yuv420 && scale > 1U) {
        scale_size = ((size_t)cfg.input.width * (size_t)cfg.rows * 3U) / 2U;
        scale_alloc = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, scale_size + MEDIA_YUV420_ALIGN_BYTES);
        if (!scale_alloc) {
            if (xiaotai_hal_video_encoder_close(handle) == XIAOTAI_ERR_BUSY) {
                encoder_slot = (media_encoder_t){.handle = handle};
            }
            return XIAOTAI_ERR_NO_MEM;
        }
        const uintptr_t aligned = ((uintptr_t)scale_alloc + (MEDIA_YUV420_ALIGN_BYTES - 1U)) &
                                  ~(uintptr_t)(MEDIA_YUV420_ALIGN_BYTES - 1U);
        scale_buf = (uint8_t *)aligned;
    }

    encoder_slot = (media_encoder_t){
        .handle = handle,
        .format = (codec == XIAOTAI_CODEC_H264) ? XIAOTAI_FRAME_H264 : XIAOTAI_FRAME_MJPEG,
        .scale_alloc = scale_alloc,
        .scale_buf = scale_buf,
        .scale_size = scale_size,
        .src_w = mode->width,
        .src_h = mode->height,
        .enc_w = cfg.input.width,
        .enc_h = cfg.input.height,
        .enc_rows = cfg.rows,
        .scale = scale,
    };
    *out = &encoder_slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t open_h264(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc,
                               xiaotai_h264_profile_t profile, media_encoder_t **out)
{
    return open_encoder(XIAOTAI_CODEC_H264, mode, desc, profile, out);
}

static xiaotai_err_t open_jpeg(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc,
                               xiaotai_h264_profile_t profile, media_encoder_t **out)
{
    return open_encoder(XIAOTAI_CODEC_JPEG, mode, desc, profile, out);
}

static xiaotai_err_t encode(media_encoder_t *e, const xiaotai_camera_frame_t *raw, bool force,
                            xiaotai_media_frame_t *frame)
{
    xiaotai_hal_video_packet_t *p = &e->packet;
    const xiaotai_camera_frame_t *input = raw;
    xiaotai_camera_frame_t scaled;

    if (e->scale > 1U) {
        if (!raw || !raw->data || raw->format != XIAOTAI_CAMERA_YUV420_PAIRED || raw->width != e->src_w ||
            raw->height != e->src_h || raw->rows < raw->height)
            return XIAOTAI_ERR_INVALID_ARG;
        const size_t min_src = ((size_t)raw->width * (size_t)raw->height * 3U) / 2U;
        if (raw->size < min_src || !e->scale_buf) return XIAOTAI_ERR_INVALID_ARG;
        if (e->scale == 2U)
            downscale_ouyy_evyy_2x(raw->data, raw->width, e->scale_buf, e->enc_w, e->enc_h, e->enc_rows);
        else
            downscale_ouyy_evyy_4x(raw->data, raw->width, e->scale_buf, e->enc_w, e->enc_h, e->enc_rows);
        scaled = *raw;
        scaled.data = e->scale_buf;
        scaled.size = e->scale_size;
        scaled.width = e->enc_w;
        scaled.height = e->enc_h;
        scaled.rows = e->enc_rows;
        input = &scaled;
    }

    xiaotai_err_t err = xiaotai_hal_video_encoder_encode(e->handle, input, force, p);
    if (!err) *frame = (xiaotai_media_frame_t){e->format, p->data, p->size, p->timestamp_ms, p->key};
    return err;
}

static xiaotai_err_t release(media_encoder_t *e, const xiaotai_media_frame_t *frame)
{
    (void)frame;
    return xiaotai_hal_video_encoder_release(e->handle, &e->packet);
}
#endif

const media_encoder_ops_t *media_encoder_for(xiaotai_video_mode_t mode)
{
#if MEDIA_HAS_DEVICES
    static const media_encoder_ops_t h264 = {XIAOTAI_CAMERA_YUV420_PAIRED, query_h264, open_h264, encode, release,
                                             close_encoder};
    static const media_encoder_ops_t jpeg = {XIAOTAI_CAMERA_YUV422 | XIAOTAI_CAMERA_YUV420_PAIRED, query_jpeg,
                                             open_jpeg, encode, release, close_encoder};
    if (mode == XIAOTAI_VIDEO_H264) return &h264;
    if (mode == XIAOTAI_VIDEO_MJPEG) return &jpeg;
#else
    (void)mode;
#endif
    return NULL;
}
