// SPDX-License-Identifier: MIT
#include "stream_internal.h"
#include "canvas.h"

static bool can_capture(const xiaotai_camera_t *cam, uint32_t format, unsigned w, unsigned h, unsigned fps)
{
    return cam && cam->set_power && cam->open && cam->borrow && cam->release && cam->close &&
           (cam->desc.formats & format) && cam->desc.max_width >= w && cam->desc.max_height >= h &&
           cam->desc.min_width <= w && cam->desc.min_height <= h && (!cam->desc.max_fps || cam->desc.max_fps >= fps);
}

static bool encoded_mode(const xiaotai_camera_t *cam, xiaotai_h264_profile_t profile, xiaotai_camera_mode_t *mode)
{
    uint8_t required;
    unsigned width, height = 720;
    switch (profile) {
    case XIAOTAI_H264_HD_WIDE:
        required = XIAOTAI_CAMERA_OUTPUT_1280X720;
        width = 1280;
        break;
    case XIAOTAI_H264_HD_STANDARD:
        required = XIAOTAI_CAMERA_OUTPUT_960X720;
        width = 960;
        break;
    case XIAOTAI_H264_HD_PORTRAIT:
        required = XIAOTAI_CAMERA_OUTPUT_720X960;
        width = 720;
        height = 960;
        break;
    default:
        return false;
    }
    if (!can_capture(cam, XIAOTAI_CAMERA_H264, width, height, 15) || !(cam->desc.flags & required)) return false;
    *mode = (xiaotai_camera_mode_t){.width = width, .height = height, .fps = 15, .format = XIAOTAI_CAMERA_H264};
    return true;
}

xiaotai_media_status_t xiaotai_media_get_video_capabilities(xiaotai_media_video_capabilities_t *out)
{
    if (!out) return XIAOTAI_MEDIA_INVALID;
    *out = (xiaotai_media_video_capabilities_t){0};
    const xiaotai_display_t *d = xiaotai_hal_display(0);
    if (d && xt_canvas_supports(d->desc.width, d->desc.height)) {
        out->screen_width = d->desc.width;
        out->screen_height = d->desc.height;
        out->down_mask = 1u << XIAOTAI_VIDEO_MJPEG;
    }
    const xiaotai_camera_t *cam = xiaotai_hal_camera(0);
    xiaotai_camera_mode_t mode;
    if (encoded_mode(cam, XIAOTAI_H264_HD_WIDE, &mode) || encoded_mode(cam, XIAOTAI_H264_HD_STANDARD, &mode) ||
        encoded_mode(cam, XIAOTAI_H264_HD_PORTRAIT, &mode)) {
        out->up_mask = 1u << XIAOTAI_VIDEO_H264;
        out->up_width = mode.width;
        out->up_height = mode.height;
        out->up_rotation_deg = cam->desc.rotation < 4 ? cam->desc.rotation * 90u : 0;
        /* This backend uses independent native H.264 and software JPEG.
         * Do not advertise the inverse pair or two hardware consumers. */
        if (out->down_mask) out->duplex_mask = xiaotai_video_duplex_bit(XIAOTAI_VIDEO_H264, XIAOTAI_VIDEO_MJPEG);
    }
    return XIAOTAI_MEDIA_OK;
}

xiaotai_video_mode_t xiaotai_media_get_preferred_video_mode(void)
{
    xiaotai_media_video_capabilities_t caps;
    xiaotai_media_get_video_capabilities(&caps);
    return caps.up_mask ? XIAOTAI_VIDEO_H264 : XIAOTAI_VIDEO_OFF;
}

xiaotai_media_status_t xt_stream_decoder_open(media_session_t *s)
{
    xiaotai_media_video_capabilities_t caps;
    xiaotai_media_get_video_capabilities(&caps);
    if (s->cfg.down_video != XIAOTAI_VIDEO_MJPEG || !(caps.down_mask & (1U << s->cfg.down_video)) ||
        (s->cfg.video && !(caps.duplex_mask & xiaotai_video_duplex_bit(s->cfg.video, s->cfg.down_video))))
        return XIAOTAI_MEDIA_UNSUPPORTED;
    int rc = xt_canvas_open(s->generation, 15, caps.screen_width, caps.screen_height);
    if (rc) return rc == -ENOMEM ? XIAOTAI_MEDIA_NO_MEMORY : rc == -EBUSY ? XIAOTAI_MEDIA_BUSY : XIAOTAI_MEDIA_IO;
    s->stream->canvas_open = true;
    return XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t media_video_prepare(media_session_t *s)
{
    if (s->cfg.video != XIAOTAI_VIDEO_H264 || !encoded_mode(s->camera, s->profile, &s->mode))
        return XIAOTAI_MEDIA_UNSUPPORTED;
    Stream *io = s->stream;
    io->picture = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, VIDEO_MAX);
    if (!io->picture) return XIAOTAI_MEDIA_NO_MEMORY;
    io->gate = XIAOTAI_MEDIA_CAMERA_LIVE;
    atomic_store(&io->video_gate, REVISION | SEND);
    return XIAOTAI_MEDIA_OK;
}

bool xt_stream_observing(const media_session_t *s)
{
    return s->phase == PREPARED ? s->stream->gate == XIAOTAI_MEDIA_CAMERA_OBSERVE : s->stream->observing;
}

bool xt_stream_publishing(const media_session_t *s)
{
    return !s->io && !s->stream->camera_changing &&
           (s->stream->gate == XIAOTAI_MEDIA_CAMERA_LIVE || s->stream->gate == XIAOTAI_MEDIA_CAMERA_BLACK);
}

static xiaotai_media_status_t change(media_session_t *s, uint64_t g, bool silence,
                                     xiaotai_media_camera_gate_t target)
{
    if (!s || s->generation != g || (s->phase != PREPARED && s->phase != RUNNING) || (silence && !s->mic))
        return XIAOTAI_MEDIA_STATE;
    if (s->inputs_changing) return XIAOTAI_MEDIA_BUSY;
    if (s->io) return XIAOTAI_MEDIA_IO;
    if (s->phase == RUNNING && target != XIAOTAI_MEDIA_CAMERA_OFF &&
        s->stream->observing != (target == XIAOTAI_MEDIA_CAMERA_OBSERVE))
        return XIAOTAI_MEDIA_STATE;
    unsigned bits = 0;
    if (target == XIAOTAI_MEDIA_CAMERA_OBSERVE) {
        if (s->cfg.decode_audio || s->cfg.transmit || s->cfg.down_video ||
            s->lanes[XIAOTAI_FRAME_VIDEO].result || s->lanes[XIAOTAI_FRAME_AUDIO].result ||
            (!s->cfg.video && !xt_local_enabled(g)))
            return XIAOTAI_MEDIA_STATE;
#if defined(XIAOTAI_MEDIA_SCENE) && XIAOTAI_MEDIA_SCENE
        const xiaotai_camera_t *cam = s->camera ? s->camera : xiaotai_hal_camera(0);
        if (!xt_observer_available(cam)) return XIAOTAI_MEDIA_UNSUPPORTED;
        if (s->phase == PREPARED && !s->camera) {
            xiaotai_media_status_t status = xt_select_camera(s, cam);
            if (status) return status;
        }
        bits = OBSERVE;
#else
        return XIAOTAI_MEDIA_UNSUPPORTED;
#endif
    } else if (target != XIAOTAI_MEDIA_CAMERA_OFF) {
        if (s->cfg.video == XIAOTAI_VIDEO_OFF) return XIAOTAI_MEDIA_STATE;
        if (target == XIAOTAI_MEDIA_CAMERA_BLACK && s->cfg.video != XIAOTAI_VIDEO_H264)
            return XIAOTAI_MEDIA_UNSUPPORTED;
        bits = SEND | (target == XIAOTAI_MEDIA_CAMERA_BLACK ? PRIVATE : 0);
    }
    Stream *io = s->stream;
    /* A prepared local session can withdraw its observation request.
     * Running sessions retain the worker to allow OBSERVE after OFF. */
    if (s->phase == PREPARED && !s->cfg.video && target == XIAOTAI_MEDIA_CAMERA_OFF)
        s->camera = NULL;
    s->inputs_changing = true;
    bool video = io->gate != target;
    unsigned mic = atomic_load(&io->audio_gate);
    bool audio = ((mic & PRIVATE) != 0) != silence;
    /* Repeated mute is also a barrier for an already borrowed frame. */
    io->audio_changing = audio || silence;
    if (audio) {
        atomic_store(&io->audio_gate, ((mic + REVISION) & ~PRIVATE) | (silence ? PRIVATE : 0));
        media_wake(MEDIA_INPUT);
        s->lanes[XIAOTAI_FRAME_AUDIO].ready = false;
        if (io->loan && !s->lanes[XIAOTAI_FRAME_AUDIO].busy) {
            audio_release(&io->tx, io->loan);
            io->loan = NULL;
        }
    }
    if (video) {
        io->camera_changing = true;
        io->gate = target;
        unsigned next = (atomic_load(&io->video_gate) + REVISION) & ~(REVISION - 1u);
        atomic_store(&io->video_gate, next | bits);
        if (s->phase == RUNNING) xiaotai_signal_give(&io->camera_work);
    }
    while ((io->audio_changing && s->lanes[XIAOTAI_FRAME_AUDIO].busy) || (video && s->lanes[XIAOTAI_FRAME_VIDEO].busy))
        media_pause_locked();
    if (video) {
        s->lanes[XIAOTAI_FRAME_VIDEO].ready = false;
        if (atomic_load(&io->video_ready) && io->video_ticket != atomic_load(&io->video_gate))
            atomic_store(&io->video_ready, false);
        io->need_key = true;
        while (s->phase == RUNNING && !s->io && atomic_load(&io->camera_ack) != atomic_load(&io->video_gate))
            media_pause_locked();
        io->camera_changing = false;
    }
    /* No audio take can observe a tentative unmute on a failed switch. */
    if (s->io && audio && !silence) atomic_fetch_or(&io->audio_gate, PRIVATE);
    io->audio_changing = false;
    s->inputs_changing = false;
    media_wake(MEDIA_SWITCH);
    return s->io ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK;
}

xiaotai_media_status_t xiaotai_media_set_inputs(uint64_t g, bool silence, xiaotai_media_camera_gate_t target)
{
    if (!g || (unsigned)target > XIAOTAI_MEDIA_CAMERA_OBSERVE) return XIAOTAI_MEDIA_INVALID;
    media_session_t *s;
    xiaotai_media_status_t rc = xt_stream_lock(&s);
    if (rc) return rc;
    rc = change(s, g, silence, target);
    media_unlock();
    return rc;
}
