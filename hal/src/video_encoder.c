// SPDX-License-Identifier: MIT
#include "xiaotai/hal_video_encoder.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/os.h"
#include <limits.h>

typedef xiaotai_hal_video_encoder_t encoder_t;
typedef xiaotai_hal_video_encoder_config_t config_t;
typedef xiaotai_hal_video_packet_t packet_t;
typedef xiaotai_hal_video_encoder_caps_t caps_t;

bool xiaotai_hal_board_ready(void);

#if defined(XIAOTAI_VIDEO_CAMERA) || defined(XIAOTAI_VIDEO_ENCODER_JPEG_HW)
#ifdef XIAOTAI_VIDEO_CAMERA
#include "encoder_internal.h"
#endif
#ifdef XIAOTAI_VIDEO_ENCODER_JPEG_HW
#include "video_encoder_internal.h"
#endif
#include "video_layout.h"

/* One device slot per codec. Static storage lets a racing close lose the
 * try-lock safely. Never nest gates or wait on another worker. Only the
 * controller may reopen after joining the previous worker. */
struct xiaotai_hal_video_encoder {
    atomic_flag gate;
    bool live, terminal, first;
    config_t config;
    union {
#ifdef XIAOTAI_VIDEO_CAMERA
        xiaotai_h264_encoder_t *h264;
        xiaotai_jpeg_encoder_t *jpeg;
#endif
#ifdef XIAOTAI_VIDEO_ENCODER_JPEG_HW
        xt_video_encoder_jpeg_t *jpeg_hw;
#endif
    } device;
    uintptr_t serial;
    packet_t *loan;
    packet_t snapshot;
};

#ifdef XIAOTAI_VIDEO_CAMERA
static encoder_t h264 = {.gate = ATOMIC_FLAG_INIT};
#endif
static encoder_t jpeg = {.gate = ATOMIC_FLAG_INIT};

static xiaotai_err_t enter(encoder_t *e)
{
#ifdef XIAOTAI_VIDEO_CAMERA
    if (e != &h264 && e != &jpeg) return XIAOTAI_ERR_INVALID_STATE;
#else
    if (e != &jpeg) return XIAOTAI_ERR_INVALID_STATE;
#endif
    return atomic_flag_test_and_set_explicit(&e->gate, memory_order_acquire) ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

static xiaotai_err_t leave(encoder_t *e, xiaotai_err_t result)
{
    atomic_flag_clear_explicit(&e->gate, memory_order_release);
    return result;
}

static xiaotai_err_t start(encoder_t *e, config_t c)
{
    const xiaotai_camera_mode_t m = c.input;
    xiaotai_err_t err;
#ifdef XIAOTAI_VIDEO_CAMERA
    if (e == &h264) {
        if (!m.fps || !c.key_interval || !c.bitrate_bps || c.min_qp > c.max_qp || c.max_qp > XIAOTAI_HAL_VIDEO_QP_MAX ||
            c.quality)
            return XIAOTAI_ERR_INVALID_ARG;
        if (c.full_range || m.width < 80 || m.height < 80 || m.width % 16 || m.height % 2 ||
            c.rows != ((m.height + 15U) & ~15U) || c.output_capacity % 128)
            return XIAOTAI_ERR_NOT_SUPPORTED;
        if (!c.output_capacity) c.output_capacity = ((size_t)m.width * c.rows / 4 + 127U) & ~127U;
        const xiaotai_h264_config_t cfg = {.width = m.width,
                                           .height = m.height,
                                           .rows = c.rows,
                                           .fps = m.fps,
                                           .key_interval = c.key_interval,
                                           .bitrate_bps = c.bitrate_bps,
                                           .min_qp = c.min_qp,
                                           .max_qp = c.max_qp,
                                           .output_capacity = c.output_capacity};
        err = xiaotai_h264_open(&cfg, &e->device.h264);
        if (!err && !e->device.h264) return XIAOTAI_FAIL;
    } else
#endif
    {
        if (c.bitrate_bps || c.key_interval || c.min_qp || c.max_qp || !c.quality ||
            c.quality > XIAOTAI_HAL_VIDEO_QUALITY_MAX)
            return XIAOTAI_ERR_INVALID_ARG;
        if (c.full_range || c.rows != m.height) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (m.format == XIAOTAI_CAMERA_YUV420_PAIRED) {
            if (m.width % 16U || m.height % 16U) return XIAOTAI_ERR_NOT_SUPPORTED;
        } else {
            if (m.width % 2U || m.height % 2U) return XIAOTAI_ERR_NOT_SUPPORTED;
        }
        if (!c.output_capacity) c.output_capacity = (size_t)m.width * m.height;
#ifdef XIAOTAI_VIDEO_ENCODER_JPEG_HW
        if (m.format == XIAOTAI_CAMERA_YUV420_PAIRED) {
            const xt_video_encoder_jpeg_config_t cfg = {
                .width = m.width,
                .height = m.height,
                .quality = c.quality,
                .output_capacity = c.output_capacity,
                .timeout_ms = 0U,
            };
            err = xt_video_encoder_jpeg_open(&cfg, &e->device.jpeg_hw);
            if (!err && !e->device.jpeg_hw) return XIAOTAI_FAIL;
        } else
#endif
#ifdef XIAOTAI_VIDEO_CAMERA
        {
            const xiaotai_jpeg_config_t cfg = {m.width, m.height, c.quality};
            err = xiaotai_jpeg_open_reserved(&cfg, c.output_capacity, &e->device.jpeg);
            if (!err && !e->device.jpeg) return XIAOTAI_FAIL;
        }
#else
        {
            return XIAOTAI_ERR_NOT_SUPPORTED;
        }
#endif
    }
    if (err == XIAOTAI_ERR_INVALID_STATE) e->terminal = true;
    if (!err) {
        e->config = c;
        e->first = true;
        e->live = true;
    }
    return err;
}

static xiaotai_err_t produce(encoder_t *e, const xiaotai_camera_frame_t *f, bool force, packet_t *p)
{
    const config_t *c = &e->config;
    const size_t pixels = (size_t)c->input.width * c->rows;
    const size_t min_bytes = (c->input.format == XIAOTAI_CAMERA_YUV420_PAIRED)
                                 ? (pixels * 3U / 2U)
                                 : (pixels * 2U);
    if (!f->data || f->width != c->input.width || f->height != c->input.height || f->format != c->input.format ||
        f->rows != c->rows || f->captured_us < 0 || f->size < min_bytes)
        return XIAOTAI_ERR_INVALID_ARG;
#ifdef XIAOTAI_VIDEO_CAMERA
    if (e == &h264 && (uintptr_t)f->data % 16) return XIAOTAI_ERR_NOT_SUPPORTED;
#else
    (void)force;
    (void)annex_b;
#endif
    const int64_t stamp = f->captured_us ? f->captured_us : xiaotai_time_us();
    packet_t next = {.timestamp_ms = (uint32_t)(stamp / 1000)};
#ifdef XIAOTAI_VIDEO_CAMERA
    if (e == &h264) {
        xiaotai_h264_packet_t out = {0};
        const bool required = e->first || force;
        xiaotai_err_t err = xiaotai_h264_encode(e->device.h264, f, required, &out);
        if (err) return err == XIAOTAI_ERR_INVALID_SIZE ? XIAOTAI_FAIL : err;
        next.data = out.data;
        next.size = out.size;
        next.encode_us = out.encode_us;
        if (!out.data || out.size > c->output_capacity || !annex_b(&next) || (required && !next.key))
            return XIAOTAI_FAIL;
    } else
#endif
    {
#ifdef XIAOTAI_VIDEO_ENCODER_JPEG_HW
        if (c->input.format == XIAOTAI_CAMERA_YUV420_PAIRED) {
            xt_video_encoder_jpeg_packet_t out = {0};
            xiaotai_err_t err = xt_video_encoder_jpeg_encode(e->device.jpeg_hw, f->data, f->size, &out);
            if (err) return err;
            if (!out.data || out.size > c->output_capacity || !baseline420(out.data, out.size, f->width, f->height))
                return XIAOTAI_FAIL;
            next.data = out.data;
            next.size = out.size;
            next.encode_us = out.encode_us;
            next.key = true;
        } else
#endif
#ifdef XIAOTAI_VIDEO_CAMERA
        {
            xiaotai_jpeg_packet_t out = {0};
            xiaotai_err_t err = xiaotai_jpeg_encode(e->device.jpeg, f, &out);
            if (err) return err;
            if (!out.data || out.size > c->output_capacity || !baseline420(out.data, out.size, f->width, f->height))
                return XIAOTAI_FAIL;
            next.data = out.data;
            next.size = out.size;
            next.encode_us = out.encode_us;
            next.key = true;
        }
#else
        {
            return XIAOTAI_ERR_NOT_SUPPORTED;
        }
#endif
    }
    if (!++e->serial) ++e->serial;
    next.release_ctx = (void *)e->serial;
    e->first = false;
    e->loan = p;
    e->snapshot = *p = next;
    return XIAOTAI_OK;
}

static bool unchanged(const packet_t *p, const packet_t *s)
{
    return p->data == s->data && p->size == s->size && p->release_ctx == s->release_ctx &&
           p->timestamp_ms == s->timestamp_ms && p->encode_us == s->encode_us && p->key == s->key && p->sps == s->sps &&
           p->pps == s->pps && p->idr == s->idr;
}
#endif

xiaotai_err_t xiaotai_hal_video_encoder_query(xiaotai_codec_t codec, caps_t *caps)
{
    if (!caps) return XIAOTAI_ERR_INVALID_ARG;
    *caps = (caps_t){.input_formats = 0U};
    if (!xiaotai_hal_board_ready()) return XIAOTAI_ERR_INVALID_STATE;
#ifdef XIAOTAI_VIDEO_ENCODER_JPEG_HW
    if (codec == XIAOTAI_CODEC_JPEG && xt_video_encoder_jpeg_available()) {
        *caps = (caps_t){XIAOTAI_CAMERA_YUV420_PAIRED, 640, 480, 0};
        return XIAOTAI_OK;
    }
#endif
#ifdef XIAOTAI_VIDEO_CAMERA
    if (codec == XIAOTAI_CODEC_H264 && xiaotai_h264_available()) {
        *caps = (caps_t){XIAOTAI_CAMERA_YUV420_PAIRED, 1920, 2032, 255};
        return XIAOTAI_OK;
    }
    /* Limit packed input to the DVP adapter's supported envelope. */
    if (codec == XIAOTAI_CODEC_JPEG && xiaotai_jpeg_available()) {
        *caps = (caps_t){XIAOTAI_CAMERA_YUV422, 320, 240, 0};
        return XIAOTAI_OK;
    }
#endif
#if !defined(XIAOTAI_VIDEO_CAMERA) && !defined(XIAOTAI_VIDEO_ENCODER_JPEG_HW)
    (void)codec;
#endif
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_hal_video_encoder_open(const config_t *c, encoder_t **out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    if (!c) return XIAOTAI_ERR_INVALID_ARG;
    caps_t caps;
    xiaotai_err_t err = xiaotai_hal_video_encoder_query(c->codec, &caps);
    if (err) return err;
#if defined(XIAOTAI_VIDEO_CAMERA) || defined(XIAOTAI_VIDEO_ENCODER_JPEG_HW)
    const xiaotai_camera_mode_t m = c->input;
    if (!m.width || !m.height || !m.format || (m.format & (m.format - 1)) || c->rows < m.height ||
        c->output_capacity > INT_MAX)
        return XIAOTAI_ERR_INVALID_ARG;
    if ((m.format & caps.input_formats) == 0U || m.width > caps.max_width || m.height > caps.max_height)
        return XIAOTAI_ERR_NOT_SUPPORTED;
#ifdef XIAOTAI_VIDEO_CAMERA
    encoder_t *e = c->codec == XIAOTAI_CODEC_H264 ? &h264 : &jpeg;
#else
    if (c->codec != XIAOTAI_CODEC_JPEG) return XIAOTAI_ERR_NOT_SUPPORTED;
    encoder_t *e = &jpeg;
#endif
    err = enter(e);
    if (err) return err;
    if (e->terminal) return leave(e, XIAOTAI_ERR_INVALID_STATE);
    if (e->live) return leave(e, XIAOTAI_ERR_BUSY);
    err = start(e, *c);
    if (!err) *out = e;
    return leave(e, err);
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_hal_video_encoder_encode(encoder_t *e, const xiaotai_camera_frame_t *f, bool force, packet_t *p)
{
    if (!e || !f || !p) return XIAOTAI_ERR_INVALID_ARG;
#if defined(XIAOTAI_VIDEO_CAMERA) || defined(XIAOTAI_VIDEO_ENCODER_JPEG_HW)
    xiaotai_err_t err = enter(e);
    if (err) return err;
    if (!e->live) return leave(e, XIAOTAI_ERR_INVALID_STATE);
    if (e->loan) return leave(e, XIAOTAI_ERR_BUSY);
    return leave(e, produce(e, f, force, p));
#else
    (void)force;
    return XIAOTAI_ERR_INVALID_STATE;
#endif
}

xiaotai_err_t xiaotai_hal_video_encoder_release(encoder_t *e, packet_t *p)
{
    if (!e || !p) return XIAOTAI_ERR_INVALID_ARG;
#if defined(XIAOTAI_VIDEO_CAMERA) || defined(XIAOTAI_VIDEO_ENCODER_JPEG_HW)
    xiaotai_err_t err = enter(e);
    if (err) return err;
    if (e->loan != p || !unchanged(p, &e->snapshot)) return leave(e, XIAOTAI_ERR_INVALID_STATE);
    /* Both devices own their buffers until the next encode or close. */
    e->loan = NULL;
    e->snapshot = *p = (packet_t){0};
    return leave(e, XIAOTAI_OK);
#else
    return XIAOTAI_ERR_INVALID_STATE;
#endif
}

xiaotai_err_t xiaotai_hal_video_encoder_close(encoder_t *e)
{
    if (!e) return XIAOTAI_ERR_INVALID_ARG;
#if defined(XIAOTAI_VIDEO_CAMERA) || defined(XIAOTAI_VIDEO_ENCODER_JPEG_HW)
    xiaotai_err_t err = enter(e);
    if (err) return err;
    if (!e->live) return leave(e, XIAOTAI_ERR_INVALID_STATE);
    if (e->loan) return leave(e, XIAOTAI_ERR_BUSY);
    e->live = false;
#ifdef XIAOTAI_VIDEO_CAMERA
    if (e == &h264) {
        err = xiaotai_h264_finish(e->device.h264);
    } else
#endif
#ifdef XIAOTAI_VIDEO_ENCODER_JPEG_HW
    if (e->config.input.format == XIAOTAI_CAMERA_YUV420_PAIRED) {
        err = xt_video_encoder_jpeg_close(e->device.jpeg_hw);
        e->device.jpeg_hw = NULL;
    } else
#endif
#ifdef XIAOTAI_VIDEO_CAMERA
    {
        err = xiaotai_jpeg_finish(e->device.jpeg);
    }
#else
    {
        err = XIAOTAI_ERR_INVALID_STATE;
    }
#endif
    return leave(e, err);
#else
    return XIAOTAI_ERR_INVALID_STATE;
#endif
}
