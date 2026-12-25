// SPDX-License-Identifier: MIT
#include "pipeline.h"
#include "xiaotai/mjpeg.h"
#include <string.h>

/* Check Annex B boundaries, not slice contents. Parameter sets must precede
 * the first IDR. Reject mixed pictures and falsely tagged recovery points. */
static bool annex_b(const xiaotai_media_frame_t *f)
{
    bool sps = false, pps = false, idr = false, delta = false;
    size_t zeros = 0;
    bool started = false;
    for (size_t i = 0; i < f->size; i++) {
        uint8_t b = f->data[i];
        if (!b) {
            ++zeros;
            continue;
        }
        if (b == 1 && zeros >= 2) {
            if (++i >= f->size || (f->data[i] & 0x80)) return false;
            unsigned type = f->data[i] & 31;
            if (!type || type >= 24) return false;
            started = true;
            if (type == 7) sps = true;
            if (type == 8) pps = true;
            if (type == 5) {
                if (!sps || !pps) return false;
                idr = true;
            }
            if (type == 1) delta = true;
        } else if (!started)
            return false;
        zeros = 0;
    }
    return f->key ? idr && !delta : delta && !idr;
}

static bool valid(xiaotai_video_mode_t mode, const xiaotai_media_frame_t *f)
{
    if (!f->data || !f->size) return false;
    if (mode == XIAOTAI_VIDEO_H264) return f->format == XIAOTAI_FRAME_H264 && annex_b(f);
    return f->format == XIAOTAI_FRAME_MJPEG && f->key && xiaotai_mjpeg_check(f->data, f->size) == XIAOTAI_MJPEG_OK;
}

xiaotai_frame_result_t media_video_submit_locked(media_session_t *s, const xiaotai_media_frame_t *f)
{
    if (!s->decoder && !s->lanes[XIAOTAI_FRAME_VIDEO].result) return XIAOTAI_FRAME_INACTIVE;
    if (s->submitting) return XIAOTAI_FRAME_AGAIN;
    s->submitting = true;
    media_unlock();
    bool ok = valid(s->decoder ? s->cfg.down_video : s->cfg.video, f);
    xiaotai_frame_result_t result = !ok ? XIAOTAI_FRAME_INVALID : s->decoder ? s->decoder->submit(f) : XIAOTAI_FRAME_OK;
    media_lock();
    s->submitting = false;
    if (s->phase != RUNNING) return XIAOTAI_FRAME_INACTIVE;
    return result;
}

/* The selected camera is fixed until restart. Access is serialized by
 * worker startup and the controller joining it before retry or disposal. */
static bool camera_terminal;

static xiaotai_media_status_t select_video(const xiaotai_camera_t *c, xiaotai_video_mode_t video,
                                           xiaotai_camera_mode_t *mode, const media_encoder_ops_t **ops)
{
    if (!c || !c->open || !c->close || !c->borrow || !c->release || !c->set_power ||
        !c->desc.max_width || !c->desc.max_height)
        return XIAOTAI_MEDIA_UNSUPPORTED;
    *ops = NULL;
    uint32_t format = 0;
    if (video == XIAOTAI_VIDEO_H264 && (c->desc.formats & XIAOTAI_CAMERA_H264)) {
        format = XIAOTAI_CAMERA_H264;
    } else if (video == XIAOTAI_VIDEO_MJPEG && (c->desc.formats & XIAOTAI_CAMERA_JPEG)) {
        format = XIAOTAI_CAMERA_JPEG;
    } else {
        *ops = media_encoder_for(video);
        if (!*ops || !(c->desc.formats & (*ops)->input_format)) return XIAOTAI_MEDIA_UNSUPPORTED;
        format = (*ops)->input_format;
    }
    *mode = (xiaotai_camera_mode_t){c->desc.max_width, c->desc.max_height, format, c->desc.max_fps};
    return *ops ? media_error((*ops)->query(mode, &c->desc)) : XIAOTAI_MEDIA_OK;
}

__attribute__((weak)) const media_decoder_ops_t *media_decoder(void) { return NULL; }

xiaotai_media_status_t xiaotai_media_get_video_capabilities(xiaotai_media_video_capabilities_t *out)
{
    if (!out) return XIAOTAI_MEDIA_INVALID;
    *out = (xiaotai_media_video_capabilities_t){0};
    const xiaotai_display_t *display = MEDIA_HAS_DEVICES ? xiaotai_hal_display(0) : NULL;
    if (display && display->desc.width && display->desc.height) {
        out->screen_width = display->desc.width;
        out->screen_height = display->desc.height;
    }
    const xiaotai_camera_t *camera = MEDIA_HAS_DEVICES ? xiaotai_hal_camera(0) : NULL;
    const media_decoder_ops_t *d = media_decoder();
    for (unsigned mode = 1; mode <= XIAOTAI_VIDEO_MJPEG; ++mode) {
        xiaotai_camera_mode_t selection;
        const media_encoder_ops_t *ops;
        if (!select_video(camera, mode, &selection, &ops)) {
            out->up_mask |= 1u << mode;
            out->up_width = selection.width;
            out->up_height = selection.height;
            /* HAL describes the sensor mounting in clockwise quarter turns. */
            out->up_rotation_deg = camera->desc.rotation < 4 ? camera->desc.rotation * 90 : 0;
        }
        if (d && d->query && d->open && d->submit && d->close && d->query(0, mode)) out->down_mask |= 1u << mode;
    }
    for (unsigned up = 1; up <= 2; ++up)
        for (unsigned down = 1; down <= 2; ++down)
            if ((out->up_mask & (1u << up)) && (out->down_mask & (1u << down)) && d->query(up, down))
                out->duplex_mask |= 1u << (2 * (up - 1) + down - 1);
    return XIAOTAI_MEDIA_OK;
}

xiaotai_video_mode_t xiaotai_media_get_preferred_video_mode(void)
{
    const xiaotai_camera_t *c = MEDIA_HAS_DEVICES ? xiaotai_hal_camera(0) : NULL;
    xiaotai_camera_mode_t mode;
    const media_encoder_ops_t *ops;
    if (!select_video(c, XIAOTAI_VIDEO_H264, &mode, &ops)) return XIAOTAI_VIDEO_H264;
    if (!select_video(c, XIAOTAI_VIDEO_MJPEG, &mode, &ops)) return XIAOTAI_VIDEO_MJPEG;
    return XIAOTAI_VIDEO_OFF;
}

xiaotai_media_status_t media_video_prepare(media_session_t *s)
{
    if (camera_terminal) return XIAOTAI_MEDIA_IO;
    const xiaotai_camera_t *c = s->camera = MEDIA_HAS_DEVICES ? xiaotai_hal_camera(0) : NULL;
    xiaotai_media_status_t status = select_video(c, s->cfg.video, &s->mode, &s->ops);
    if (status) return status;
    if (s->ops) {
        media_encoder_t *encoder = NULL;
        xiaotai_err_t err = s->ops->open(&s->mode, &c->desc, s->profile, &encoder);
        if (err) return media_error(err);
        if (!encoder) return XIAOTAI_MEDIA_IO;
        s->encoder = encoder;
    }
    return XIAOTAI_MEDIA_OK;
}

static uint32_t elapsed(int64_t start)
{
    int64_t us = xiaotai_time_us() - start;
    return us > UINT32_MAX ? UINT32_MAX : us > 0 ? (uint32_t)us : 0;
}

/* Target 15-20 fps ceiling for live H.264 streams (15 fps for VoIP): smooths
 * high-rate sensors (e.g. 45 fps -> 15 fps) without dropping frames from
 * cameras already running at or below the target rate. */
#define MEDIA_H264_MIN_INTERVAL_US 50000LL
#define MEDIA_H264_VOIP_MIN_INTERVAL_US 62000LL
/* Throttle repeated keyframe requests while waiting for an asynchronous
 * camera IDR frame to take effect. */
#define MEDIA_H264_KEYFRAME_RETRY_US 500000ULL

static void request_camera_keyframe(const xiaotai_camera_t *c, bool *has_req_us, uint64_t *last_req_us)
{
    if (!c->request_keyframe) return;
    const uint64_t now_us = (uint64_t)xiaotai_time_us();
    if (!*has_req_us || (uint64_t)(now_us - *last_req_us) >= MEDIA_H264_KEYFRAME_RETRY_US) {
        (void)c->request_keyframe(c->self);
        *last_req_us = now_us;
        *has_req_us = true;
    }
}

static void stream(media_session_t *s)
{
    const xiaotai_camera_t *c = s->camera;
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_VIDEO];
    const bool pace = s->ops && s->cfg.video == XIAOTAI_VIDEO_MJPEG && s->cfg.decode_audio;
    const bool h264_throttle = s->ops && s->cfg.video == XIAOTAI_VIDEO_H264;
    const bool native_h264 = !s->ops && s->cfg.video == XIAOTAI_VIDEO_H264;
    int64_t next_us = 0;
    bool has_last_h264_us = false;
    int64_t last_h264_us = 0;
    bool wait_keyframe = false;
    bool has_key_req_us = false;
    uint64_t last_key_req_us = 0;
    s->key = true;
    while (s->phase == RUNNING) {
        /* Wait without a camera loan. Recheck stop at least every 20 ms. */
        if (pace && next_us) {
            int64_t left = next_us - xiaotai_time_us();
            if (left > 0) {
                media_unlock();
                xiaotai_delay_ms(left > 20000 ? 20 : (uint32_t)((left + 999) / 1000));
                media_lock();
                continue;
            }
        }
        bool req_key = false;
        if (native_h264 && s->key) {
            s->key = false;
            wait_keyframe = true;
            req_key = true;
        }
        media_unlock();
        if (req_key) request_camera_keyframe(c, &has_key_req_us, &last_key_req_us);
        xiaotai_camera_frame_t raw = {0};
        int64_t start = xiaotai_time_us();
        xiaotai_err_t err = c->borrow(c->self, &raw);
        uint32_t wait = elapsed(start);
        if (err) {
            if (err != XIAOTAI_ERR_NOT_FOUND && err != XIAOTAI_ERR_TIMEOUT) media_fault(s);
            xiaotai_delay_ms(err == XIAOTAI_ERR_NOT_FOUND ? 1 : 20);
            media_lock();
            continue;
        }
        const uint8_t *bytes = raw.data;
        bool invalid = true;
        for (size_t i = 1; bytes && i < raw.size; i++) {
            if (bytes[i] != bytes[0]) {
                invalid = false;
                break;
            }
        }
        const int64_t stamp_us = raw.captured_us > 0 ? raw.captured_us : xiaotai_time_us();
        const int64_t h264_min_interval_us =
            (s->profile == XIAOTAI_H264_VOIP) ? MEDIA_H264_VOIP_MIN_INTERVAL_US : MEDIA_H264_MIN_INTERVAL_US;
        const bool throttled = h264_throttle && has_last_h264_us && stamp_us > last_h264_us &&
                               (stamp_us - last_h264_us) < h264_min_interval_us;
        /* Consume requests only at encode admission, not on an empty poll or throttled frame. */
        media_lock();
        xiaotai_media_diagnostics_t *d = &s->diag;
        media_add(&d->raw_frames, 1);
        media_add(&d->raw_checked, 1);
        if (invalid) media_add(&d->raw_invalid, 1);
        d->raw_width = raw.width;
        d->raw_height = raw.height;
        d->raw_bytes = raw.size > UINT32_MAX ? UINT32_MAX : (uint32_t)raw.size;
        d->raw_wait_us = wait;
        bool running = s->phase == RUNNING;
        bool force = false;
        if (running && !throttled) {
            force = s->key;
            s->key = false;
        }
        media_unlock();
        if (!running || throttled) {
            if (c->release(c->self, &raw)) media_fault(s);
            media_lock();
            if (!running) break;
            continue;
        }
        if (native_h264 && force) wait_keyframe = true;
        xiaotai_media_frame_t packet = {
            .data = raw.data,
            .size = raw.size,
            .format = native_h264 ? XIAOTAI_FRAME_H264 : XIAOTAI_FRAME_MJPEG,
            .key = native_h264 ? raw.key : true,
        };
        uint32_t duration = 0;
        bool loan = false;
        if (!raw.data || !raw.size || raw.format != s->mode.format)
            err = XIAOTAI_ERR_INVALID_ARG;
        else if (s->ops) {
            start = xiaotai_time_us();
            if (pace) next_us = start + 125000; /* 8 fps */
            err = s->ops->encode(s->encoder, &raw, force, &packet);
            duration = elapsed(start);
            loan = !err;
        } else {
            packet.timestamp_ms = (uint32_t)(stamp_us / 1000);
        }
        const bool frame_valid = !err && valid(s->cfg.video, &packet);
        const bool awaiting_key = native_h264 && frame_valid && wait_keyframe && !packet.key;
        const bool good = frame_valid && !awaiting_key && (!force || packet.key);
        if (native_h264 && good && packet.key) {
            wait_keyframe = false;
            has_key_req_us = false;
        }
        if (good && h264_throttle) {
            last_h264_us = stamp_us;
            has_last_h264_us = true;
        }
        media_lock();
        if (loan) d->encode_us = duration;
        if (!good) media_add(&d->video_drops, 1);
        if (good && s->phase == RUNNING) {
            lane->frame = packet;
            lane->ready = true;
            while ((lane->ready && s->phase == RUNNING) || lane->busy) {
                media_pause_locked();
            }
            lane->ready = false;
        }
        media_unlock();
        bool failed = loan && s->ops->release(s->encoder, &packet);
        if (c->release(c->self, &raw)) failed = true;
        if (failed || (!good && !awaiting_key)) {
            if (failed || err != XIAOTAI_ERR_BUSY) media_fault(s);
            xiaotai_delay_ms(20);
        } else if (awaiting_key) {
            request_camera_keyframe(c, &has_key_req_us, &last_key_req_us);
        }
        media_lock();
        if (failed || (!good && !awaiting_key)) s->key = true;
    }
}

/* The camera loan never leaves this worker. A polling task only sees bytes
 * until its callback returns, including when stop has fenced new calls. */
void media_camera_task(void *arg)
{
    static bool prepared;
    media_session_t *s = arg;
    const xiaotai_camera_t *c = s->camera;
    xiaotai_err_t err = camera_terminal ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK;
    if (!prepared && c->prepare) {
        prepared = true;
        err = c->prepare(c->self);
    }
    if (!err) err = c->set_power(c->self, true);
    bool power = !err;
    if (power) {
        err = c->open(c->self, &s->mode);
        if (err == XIAOTAI_ERR_INVALID_STATE) camera_terminal = true;
    }
    media_lock();
    s->video_status = media_error(err);
    s->video_starting = false;
    while (s->phase == STARTING) media_pause_locked();
    if (!err) stream(s);
    media_unlock();
    if (power) {
        if (c->close(c->self)) media_fault(s);
        if (c->set_power(c->self, false)) media_fault(s);
    }
    media_finished(s);
}
