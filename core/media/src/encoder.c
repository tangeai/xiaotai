// SPDX-License-Identifier: MIT
#include "encoder.h"

#if MEDIA_HAS_DEVICES
#include "xiaotai/hal_video_encoder.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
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
    MEDIA_MJPEG_YUV422_QUALITY = 78U,
    MEDIA_YUV420_ALIGN_BYTES = 16U,
};

/* The single pipeline owns this slot from prepare until the camera worker
 * has joined. Keep the original loan descriptor at a stable address. */
struct media_encoder {
    xiaotai_hal_video_encoder_t *handle;
    xiaotai_hal_video_packet_t packet;
    xiaotai_camera_frame_t view;
    xiaotai_frame_format_t format;
    uint8_t *scale_alloc;
    uint8_t *scale_buf;
    size_t scale_size;
    uint16_t src_w, src_h;
    uint16_t enc_w, enc_h, enc_rows;
    uint8_t scale;
};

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

/* H.264 pre-scaling. O_UYY_E_VYY stores U on the even row and V on its immediate
 * successor. Keep both rows of one chroma cell and average only across
 * each row. can_scale_yuv420 guarantees whole row pairs and complete
 * tiles of eight input triplets, with no reads from padding. */
static void downscale_ouyy_evyy_2x(const uint8_t *restrict src, uint16_t src_w, uint8_t *restrict dst,
                                   uint16_t dst_w, uint16_t dst_h, uint16_t dst_rows)
{
    const size_t stride = (size_t)src_w * 3U / 2U;
    const size_t out_stride = (size_t)dst_w * 3U / 2U;
    for (unsigned y = 0; y < dst_h; ++y) {
        const unsigned sy = (y / 2) * 4 + y % 2; /* rows 0, 1 of 4 */
        const uint8_t *p = src + sy * stride;
        uint8_t *d = dst + y * out_stride;
        for (size_t x = 0; x < out_stride; x += 12) {
            for (unsigned i = 0; i < 4; ++i, p += 6, d += 3) {
                d[0] = (uint8_t)((p[0] + p[3] + 1) >> 1);
                d[1] = (uint8_t)((p[1] + p[2] + 1) >> 1);
                d[2] = (uint8_t)((p[4] + p[5] + 1) >> 1);
            }
        }
    }
    if (dst_rows > dst_h) fill_padding_rows(dst, dst_w, dst_h, dst_rows);
}

static void downscale_ouyy_evyy_4x(const uint8_t *restrict src, uint16_t src_w, uint8_t *restrict dst,
                                   uint16_t dst_w, uint16_t dst_h, uint16_t dst_rows)
{
    const size_t stride = (size_t)src_w * 3U / 2U;
    const size_t out_stride = (size_t)dst_w * 3U / 2U;
    for (unsigned y = 0; y < dst_h; ++y) {
        const unsigned sy = (y / 2) * 8 + 2 + y % 2; /* rows 2, 3 of 8 */
        const uint8_t *p = src + sy * stride;
        uint8_t *d = dst + y * out_stride;
        for (size_t x = 0; x < out_stride; x += 6) {
            for (unsigned i = 0; i < 2; ++i, p += 12, d += 3) {
                d[0] = (uint8_t)((p[0] + p[3] + p[6] + p[9] + 2) >> 2);
                d[1] = (uint8_t)((p[1] + p[2] + p[4] + p[5] + 2) >> 2);
                d[2] = (uint8_t)((p[7] + p[8] + p[10] + p[11] + 2) >> 2);
            }
        }
    }
    if (dst_rows > dst_h) fill_padding_rows(dst, dst_w, dst_h, dst_rows);
}

/* MJPEG retains its full two-dimensional box filters. */
/* Each tile covers four rows of eight consecutive UYY/VYY triplets.
 * Fold vertical chroma pairs and 2x2 luma boxes separately, rounding once.
 * Input width is divisible by 32, so no partial tile or speculative load. */
static void box_ouyy_evyy_2x(const uint8_t *restrict src, uint16_t src_w, uint8_t *restrict dst,
                             uint16_t dst_w, uint16_t dst_h, uint16_t dst_rows)
{
    const size_t stride = (size_t)src_w * 3U / 2U;
    const size_t out_stride = (size_t)dst_w * 3U / 2U;
    enum { TRIPLETS = 8 };
    for (unsigned y = 0; y < dst_h; y += 2) {
        for (size_t x = 0; x < out_stride; x += TRIPLETS * 3 / 2) {
            const uint8_t *p = src + y * 2U * stride + x * 2U;
            uint8_t *top = dst + y * out_stride + x;
            uint8_t *bottom = top + out_stride;
            uint16_t u[TRIPLETS], v[TRIPLETS], a[TRIPLETS], b[TRIPLETS];
            for (unsigned i = 0; i < TRIPLETS; ++i) {
                const uint8_t *q = p + 3 * i;
                u[i] = q[0] + q[2 * stride];
                v[i] = q[stride] + q[3 * stride];
                a[i] = q[1] + q[2] + q[stride + 1] + q[stride + 2];
                b[i] = q[2 * stride + 1] + q[2 * stride + 2] + q[3 * stride + 1] + q[3 * stride + 2];
            }
            for (unsigned i = 0; i < TRIPLETS; i += 2, top += 3, bottom += 3) {
                top[0] = (uint8_t)((u[i] + u[i + 1] + 2) >> 2);
                bottom[0] = (uint8_t)((v[i] + v[i + 1] + 2) >> 2);
                top[1] = (uint8_t)((a[i] + 2) >> 2);
                bottom[1] = (uint8_t)((b[i] + 2) >> 2);
                top[2] = (uint8_t)((a[i + 1] + 2) >> 2);
                bottom[2] = (uint8_t)((b[i + 1] + 2) >> 2);
            }
        }
    }
    if (dst_rows > dst_h) fill_padding_rows(dst, dst_w, dst_h, dst_rows);
}

/* Portable 4x box filter for packed O_UYY_E_VYY. Input widths are
 * multiples of 64 pixels, so two output pairs fill a tile exactly.
 * Fold rows first, keeping U and V separate until the horizontal sums. */
static inline uint16_t sum_luma_2x4(const uint8_t *p, size_t stride)
{
    return p[1] + p[2] + p[stride + 1] + p[stride + 2] +
           p[2 * stride + 1] + p[2 * stride + 2] + p[3 * stride + 1] + p[3 * stride + 2];
}

static void box_ouyy_evyy_4x(const uint8_t *restrict src, uint16_t src_w, uint8_t *restrict dst,
                             uint16_t dst_w, uint16_t dst_h, uint16_t dst_rows)
{
    const size_t stride = (size_t)src_w * 3U / 2U;
    const size_t out_stride = (size_t)dst_w * 3U / 2U;
    enum { TRIPLETS = 8 };
    for (unsigned y = 0; y < dst_h; y += 2) {
        for (size_t x = 0; x < out_stride; x += TRIPLETS * 3 / 4) {
            const uint8_t *p = src + y * 4U * stride + x * 4U;
            uint8_t *top = dst + y * out_stride + x;
            uint8_t *bottom = top + out_stride;
            /* Eight 8-bit luma samples sum to at most 2040. */
            uint16_t u[TRIPLETS], v[TRIPLETS], a[TRIPLETS], b[TRIPLETS];
            for (unsigned i = 0; i < TRIPLETS; ++i) {
                const uint8_t *q = p + 3 * i;
                u[i] = q[0] + q[2 * stride] + q[4 * stride] + q[6 * stride];
                v[i] = q[stride] + q[3 * stride] + q[5 * stride] + q[7 * stride];
                a[i] = sum_luma_2x4(q, stride);
                b[i] = sum_luma_2x4(q + 4 * stride, stride);
            }
            for (unsigned i = 0; i < TRIPLETS; i += 4, top += 3, bottom += 3) {
                top[0] = (uint8_t)((u[i] + u[i + 1] + u[i + 2] + u[i + 3] + 8) >> 4);
                bottom[0] = (uint8_t)((v[i] + v[i + 1] + v[i + 2] + v[i + 3] + 8) >> 4);
                top[1] = (uint8_t)((a[i] + a[i + 1] + 8) >> 4);
                bottom[1] = (uint8_t)((b[i] + b[i + 1] + 8) >> 4);
                top[2] = (uint8_t)((a[i + 2] + a[i + 3] + 8) >> 4);
                bottom[2] = (uint8_t)((b[i + 2] + b[i + 3] + 8) >> 4);
            }
        }
    }
    if (dst_rows > dst_h) fill_padding_rows(dst, dst_w, dst_h, dst_rows);
}

static void fill_h264_config(xiaotai_hal_video_encoder_config_t *cfg, const xiaotai_camera_mode_t *mode,
                             const xiaotai_camera_desc_t *desc, xiaotai_h264_profile_t profile, uint8_t scale,
                             bool crop, bool fallback)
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
    if (crop) {
        cfg->input.height = cfg->rows = MEDIA_H264_CROP_HEIGHT;
        if (!cfg->input.fps || cfg->input.fps > 20U) cfg->input.fps = 20U;
        cfg->bitrate_bps = 2000000U;
        cfg->min_qp = 24U;
        cfg->max_qp = 42U;
        cfg->key_interval = 40U;
    } else if (profile == XIAOTAI_H264_SELF_TEST) {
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
        cfg->bitrate_bps = 1400000U;
        cfg->min_qp = 22U;
        cfg->max_qp = 40U;
        cfg->key_interval = 40U;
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

/* Commit the singleton only after every resource for this tier is ready. */
static xiaotai_err_t finish_open(const xiaotai_camera_mode_t *mode, xiaotai_hal_video_encoder_config_t cfg,
                                 xiaotai_hal_video_encoder_t *handle, uint8_t scale, media_encoder_t **out)
{
    static media_encoder_t slot;
    uint8_t *scale_alloc = NULL;
    uint8_t *scale_buf = NULL;
    size_t scale_size = 0U;
    if (scale > 1U) {
        scale_size = ((size_t)cfg.input.width * (size_t)cfg.rows * 3U) / 2U;
        scale_alloc = (uint8_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, scale_size + MEDIA_YUV420_ALIGN_BYTES);
        if (!scale_alloc) {
            xiaotai_err_t err = xiaotai_hal_video_encoder_close(handle);
            return err ? err : XIAOTAI_ERR_NO_MEM;
        }
        const uintptr_t aligned = ((uintptr_t)scale_alloc + (MEDIA_YUV420_ALIGN_BYTES - 1U)) &
                                  ~(uintptr_t)(MEDIA_YUV420_ALIGN_BYTES - 1U);
        scale_buf = (uint8_t *)aligned;
    }

    slot = (media_encoder_t){
        .handle = handle,
        .format = (cfg.codec == XIAOTAI_CODEC_H264) ? XIAOTAI_FRAME_H264 : XIAOTAI_FRAME_MJPEG,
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
    *out = &slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t open_h264(const xiaotai_camera_mode_t *target, const xiaotai_camera_desc_t *desc,
                               xiaotai_h264_profile_t profile, media_encoder_t **out)
{
    if (target->format != XIAOTAI_CAMERA_YUV420_PAIRED) return XIAOTAI_ERR_NOT_SUPPORTED;
    xiaotai_camera_mode_t source = *target;
    source.height = desc->max_height;
    bool crop = target->height == MEDIA_H264_CROP_HEIGHT && media_live_sensor(&source, profile);
    const xiaotai_camera_mode_t *mode = crop ? &source : target;
    const bool live_sensor = media_live_sensor(mode, profile);
    uint8_t scale = crop ? 1U : select_initial_h264_scale(mode->width, mode->height, profile);
    bool fallback = false;
    for (;;) {
        /* Each HAL open queries and validates the actual target, never the
         * previous tier. Only the final tier uses the low-rate preset. */
        xiaotai_hal_video_encoder_config_t cfg;
        fill_h264_config(&cfg, mode, desc, profile, scale, crop, fallback);
        xiaotai_hal_video_encoder_t *handle = NULL;
        xiaotai_err_t err = xiaotai_hal_video_encoder_open(&cfg, &handle);
        const bool opened = !err;
        if (opened) err = finish_open(mode, cfg, handle, scale, out);
        if (err != XIAOTAI_ERR_NO_MEM || fallback || (opened && !live_sensor) ||
            (cfg.input.width <= MEDIA_H264_FALLBACK_WIDTH && cfg.input.height <= MEDIA_H264_FALLBACK_HEIGHT))
            return err;
        const uint8_t next = (uint8_t)(scale * 2U);
        if (!can_scale_yuv420(mode->width, mode->height, next)) return err;
        XIAOTAI_LOGW("media", "H.264 %ux%u %s NO_MEM, retry %ux%u", (unsigned)cfg.input.width,
                     (unsigned)cfg.input.height, opened ? "prescale" : "open",
                     (unsigned)mode->width / next, (unsigned)mode->height / next);
        fallback = !crop;
        crop = false;
        scale = next;
    }
}

static xiaotai_err_t open_jpeg(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc,
                               xiaotai_h264_profile_t profile, media_encoder_t **out)
{
    (void)profile;
    xiaotai_hal_video_encoder_config_t cfg = {0};
    xiaotai_hal_video_encoder_t *handle = NULL;
    uint8_t scale = 1U;
    xiaotai_err_t err;
    if (mode->format == XIAOTAI_CAMERA_YUV420_PAIRED) {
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

    return err ? err : finish_open(mode, cfg, handle, scale, out);
}

static xiaotai_err_t encode(media_encoder_t *e, const xiaotai_camera_frame_t *raw, bool force,
                            xiaotai_media_frame_t *frame)
{
    xiaotai_hal_video_packet_t *p = &e->packet;
    const xiaotai_camera_frame_t *input = raw;

    const bool crop = e->scale == 1U && e->src_h != e->enc_h;
    if (crop || e->scale > 1U) {
        if (!raw || !raw->data || raw->format != XIAOTAI_CAMERA_YUV420_PAIRED || raw->width != e->src_w ||
            raw->height != e->src_h || raw->rows < raw->height)
            return XIAOTAI_ERR_INVALID_ARG;
        const size_t min_src = ((size_t)raw->width * (size_t)raw->height * 3U) / 2U;
        if (raw->size < min_src) return XIAOTAI_ERR_INVALID_ARG;
    }
    if (crop) {
        /* Paired chroma starts on an even row. Rows 120..839 form a
         * macroblock-aligned view with the original packed stride. */
        const size_t stride = (size_t)e->src_w * 3U / 2U;
        const unsigned top = (e->src_h - e->enc_h) / 2U;
        e->view = *raw;
        e->view.data = raw->data + top * stride;
        e->view.size = e->enc_rows * stride;
        e->view.height = e->view.rows = e->enc_h;
        input = &e->view;
    } else if (e->scale > 1U) {
        if (!e->scale_buf) return XIAOTAI_ERR_INVALID_ARG;
        if (e->format == XIAOTAI_FRAME_MJPEG) {
            if (e->scale == 2U)
                box_ouyy_evyy_2x(raw->data, raw->width, e->scale_buf, e->enc_w, e->enc_h, e->enc_rows);
            else
                box_ouyy_evyy_4x(raw->data, raw->width, e->scale_buf, e->enc_w, e->enc_h, e->enc_rows);
        } else {
            const int64_t begin = xiaotai_time_us();
            if (e->scale == 2U)
                downscale_ouyy_evyy_2x(raw->data, raw->width, e->scale_buf, e->enc_w, e->enc_h, e->enc_rows);
            else
                downscale_ouyy_evyy_4x(raw->data, raw->width, e->scale_buf, e->enc_w, e->enc_h, e->enc_rows);
            const int64_t end = xiaotai_time_us();
            media_video_scaled(end > begin ? (uint32_t)(end - begin) : 0);
        }
        e->view = *raw;
        e->view.data = e->scale_buf;
        e->view.size = e->scale_size;
        e->view.width = e->enc_w;
        e->view.height = e->enc_h;
        e->view.rows = e->enc_rows;
        input = &e->view;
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

static xiaotai_err_t close_encoder(media_encoder_t *e)
{
    xiaotai_err_t err = xiaotai_hal_video_encoder_close(e->handle);
    if (err != XIAOTAI_ERR_BUSY) {
        xiaotai_mem_free(e->scale_alloc);
        *e = (media_encoder_t){0};
    }
    return err;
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
