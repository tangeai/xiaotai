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
    if (!s->camera) return XIAOTAI_FRAME_INACTIVE;
    if (s->submitting || s->diagnostic.data) return XIAOTAI_FRAME_AGAIN;
    s->submitting = true;
    media_unlock();
    bool ok = valid(s->cfg.video, f);
    uint8_t *copy = ok ? xiaotai_mem_alloc(XIAOTAI_MEM_BULK, f->size) : NULL;
    if (copy) memcpy(copy, f->data, f->size);
    media_lock();
    s->submitting = false;
    if (!ok) return XIAOTAI_FRAME_INVALID;
    if (!copy) return XIAOTAI_FRAME_AGAIN;
    s->diagnostic = *f;
    s->diagnostic.data = copy;
    return XIAOTAI_FRAME_OK;
}

/* The selected camera is fixed until restart. Access is serialized by
 * worker startup and the controller joining it before retry or disposal. */
static bool camera_terminal;

xiaotai_media_status_t media_video_prepare(media_session_t *s)
{
    if (camera_terminal) return XIAOTAI_MEDIA_IO;
    const xiaotai_camera_t *c = s->camera = MEDIA_HAS_DEVICES ? xiaotai_hal_camera(0) : NULL;
    if (!c || !c->open || !c->close || !c->borrow || !c->release || !c->set_power) return XIAOTAI_MEDIA_UNSUPPORTED;
    uint32_t format = XIAOTAI_CAMERA_JPEG;
    if (s->cfg.video != XIAOTAI_VIDEO_MJPEG || !(c->desc.formats & format)) {
        s->ops = media_encoder_for(s->cfg.video);
        if (!s->ops || !(c->desc.formats & s->ops->input_format)) return XIAOTAI_MEDIA_UNSUPPORTED;
        format = s->ops->input_format;
    }
    s->mode = (xiaotai_camera_mode_t){c->desc.max_width, c->desc.max_height, format, c->desc.max_fps};
    if (s->ops) {
        media_encoder_t *encoder = NULL;
        xiaotai_err_t err = s->ops->open(&s->mode, &c->desc, &encoder);
        if (err) return media_error(err);
        if (!encoder) return XIAOTAI_MEDIA_IO;
        s->encoder = encoder;
    }
    return XIAOTAI_MEDIA_OK;
}

static void consume_diagnostic(media_session_t *s)
{
    if (!s->diagnostic.data) return;
    xiaotai_media_frame_t frame = s->diagnostic;
    s->diagnostic.data = NULL;
    media_unlock();
    if (!valid(s->cfg.video, &frame)) media_fault(s);
    xiaotai_mem_free((void *)frame.data);
    media_lock();
}

static void stream(media_session_t *s)
{
    const xiaotai_camera_t *c = s->camera;
    media_lane_t *lane = &s->lanes[XIAOTAI_FRAME_VIDEO];
    s->key = true;
    while (s->phase == RUNNING) {
        consume_diagnostic(s);
        if (s->phase != RUNNING) break;
        media_unlock();
        xiaotai_camera_frame_t raw = {0};
        xiaotai_err_t err = c->borrow(c->self, &raw);
        if (err) {
            if (err != XIAOTAI_ERR_NOT_FOUND && err != XIAOTAI_ERR_TIMEOUT) media_fault(s);
            xiaotai_delay_ms(err == XIAOTAI_ERR_NOT_FOUND ? 1 : 20);
            media_lock();
            continue;
        }
        /* Consume requests only at encode admission, not on an empty poll. */
        media_lock();
        bool force = s->key;
        s->key = false;
        bool running = s->phase == RUNNING;
        media_unlock();
        if (!running) {
            if (c->release(c->self, &raw)) media_fault(s);
            media_lock();
            break;
        }
        xiaotai_media_frame_t packet = {
            .data = raw.data, .size = raw.size, .format = XIAOTAI_FRAME_MJPEG, .key = true};
        bool loan = false;
        if (!raw.data || !raw.size || raw.format != s->mode.format)
            err = XIAOTAI_ERR_INVALID_ARG;
        else if (s->ops) {
            err = s->ops->encode(s->encoder, &raw, force, &packet);
            loan = !err;
        }
        else
            packet.timestamp_ms = (uint32_t)((raw.captured_us > 0 ? raw.captured_us : xiaotai_time_us()) / 1000);
        bool good = !err && valid(s->cfg.video, &packet) && (!force || packet.key);
        media_lock();
        if (good && s->phase == RUNNING) {
            lane->frame = packet;
            lane->ready = true;
            while ((lane->ready && s->phase == RUNNING) || lane->busy) {
                consume_diagnostic(s);
                media_pause_locked();
            }
            lane->ready = false;
        }
        media_unlock();
        bool failed = loan && s->ops->release(s->encoder, &packet);
        if (c->release(c->self, &raw)) failed = true;
        if (failed || !good) {
            if (failed || err != XIAOTAI_ERR_BUSY) media_fault(s);
            xiaotai_delay_ms(20);
        }
        media_lock();
        if (failed || !good) s->key = true;
    }
    while (s->submitting) media_pause_locked();
    consume_diagnostic(s);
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
