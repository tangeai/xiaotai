// SPDX-License-Identifier: MIT
#include "encoder.h"

#if MEDIA_HAS_DEVICES
#include "xiaotai/hal_video_encoder.h"

/* The single pipeline owns this slot from prepare until the camera worker
 * has joined. Keep the original loan descriptor at a stable address. */
struct media_encoder {
    xiaotai_hal_video_encoder_t *handle;
    xiaotai_hal_video_packet_t packet;
    xiaotai_frame_format_t format;
};

static unsigned input_rows(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc)
{
    const unsigned align = desc->row_align ? desc->row_align : 1;
    return (mode->height + align - 1) / align * align;
}

/* HAL query reports the envelope. Also enforce the raw layout constraints
 * of HAL open without reserving the encoder or any packet buffers. */
static xiaotai_err_t query_encoder(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc)
{
    const bool h264 = mode->format == XIAOTAI_CAMERA_YUV420_PAIRED;
    xiaotai_hal_video_encoder_caps_t caps;
    xiaotai_err_t err = xiaotai_hal_video_encoder_query(h264 ? XIAOTAI_CODEC_H264 : XIAOTAI_CODEC_JPEG, &caps);
    if (err) return err;
    const unsigned rows = input_rows(mode, desc);
    if (mode->format != caps.input_formats || mode->width > caps.max_width || mode->height > caps.max_height ||
        (caps.max_fps && mode->fps > caps.max_fps) || (desc->flags & XIAOTAI_CAMERA_FULL_RANGE) ||
        rows > UINT16_MAX || mode->height % 2)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    if (h264) {
        if (mode->width < 80 || mode->height < 80 || mode->width % 16 || rows != ((mode->height + 15U) & ~15U))
            return XIAOTAI_ERR_NOT_SUPPORTED;
    } else if (mode->width % 2 || rows != mode->height) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t open_encoder(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc,
                                  xiaotai_h264_profile_t profile, media_encoder_t **out)
{
    static media_encoder_t slot;
    const bool h264 = mode->format == XIAOTAI_CAMERA_YUV420_PAIRED;
    xiaotai_hal_video_encoder_config_t cfg = {
        .codec = h264 ? XIAOTAI_CODEC_H264 : XIAOTAI_CODEC_JPEG,
        .input = *mode,
        .rows = (uint16_t)input_rows(mode, desc),
        .full_range = (desc->flags & XIAOTAI_CAMERA_FULL_RANGE) != 0,
    };
    /* HAL open queries capability and validates
     * the exact raw layout before reserving any device buffers.
     * Live H.264 caps RC fps at 20 (matching video.c throttle ceiling) and uses
     * 1.2 Mbps with 30-frame GOP so HD IDR frames stay within the transport
     * single-frame budget while preserving clarity. */
    if (h264) {
        if (profile == XIAOTAI_H264_SELF_TEST) {
            if (!cfg.input.fps) cfg.input.fps = 30;
            cfg.bitrate_bps = 2000000;
        } else {
            if (!cfg.input.fps || cfg.input.fps > 20) cfg.input.fps = 20;
            cfg.bitrate_bps = 1200000;
        }
        cfg.key_interval = 30;
        cfg.min_qp = 20;
        cfg.max_qp = 40;
    } else {
        cfg.quality = 60;
    }
    xiaotai_err_t err = xiaotai_hal_video_encoder_open(&cfg, &slot.handle);
    if (err) return err;
    slot.format = h264 ? XIAOTAI_FRAME_H264 : XIAOTAI_FRAME_MJPEG;
    *out = &slot;
    return XIAOTAI_OK;
}

static xiaotai_err_t encode(media_encoder_t *e, const xiaotai_camera_frame_t *raw, bool force,
                            xiaotai_media_frame_t *frame)
{
    xiaotai_hal_video_packet_t *p = &e->packet;
    xiaotai_err_t err = xiaotai_hal_video_encoder_encode(e->handle, raw, force, p);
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
    return xiaotai_hal_video_encoder_close(e->handle);
}
#endif

const media_encoder_ops_t *media_encoder_for(xiaotai_video_mode_t mode)
{
#if MEDIA_HAS_DEVICES
    static const media_encoder_ops_t h264 = {XIAOTAI_CAMERA_YUV420_PAIRED, query_encoder, open_encoder, encode, release, close_encoder};
    static const media_encoder_ops_t jpeg = {XIAOTAI_CAMERA_YUV422, query_encoder, open_encoder, encode, release, close_encoder};
    if (mode == XIAOTAI_VIDEO_H264) return &h264;
    if (mode == XIAOTAI_VIDEO_MJPEG) return &jpeg;
#else
    (void)mode;
#endif
    return NULL;
}
