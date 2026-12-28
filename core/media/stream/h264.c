// SPDX-License-Identifier: MIT
#include "stream_internal.h"
#include "black_h264.h"

enum { REOPEN_GAP_US = 550000, PUBLISH_TIMEOUT_US = 3000000 };

/* One published access unit at most. The sender's loan never pins a camera
 * buffer. On a gap resume on a fresh IDR, including after a privacy toggle. */
static bool publish(Stream *s, unsigned gate, const uint8_t *data, size_t size, bool key, uint32_t stamp)
{
    if (!data || !size || size > VIDEO_MAX || atomic_load(&s->video_ready) || gate != atomic_load(&s->video_gate))
        return false;
    memcpy(s->picture, data, size);
    s->image = (xiaotai_media_frame_t){
        .format = XIAOTAI_FRAME_H264, .data = s->picture, .size = size, .timestamp_ms = stamp, .key = key};
    s->video_ticket = gate;
    atomic_store(&s->video_ready, true);
    return true;
}

static atomic_bool retiring;
bool xt_camera_busy(void)
{
    return atomic_load(&retiring);
}

bool xt_camera_close(CameraLease *lease)
{
    const xiaotai_camera_t *cam = lease->device;
    /* A pending model close does not delay sensor shutdown. */
    bool pending = lease->analysis && lease->retire(&lease->analysis);
    if (lease->borrowed) {
        if (cam->release(cam->self, &lease->frame)) return false;
        lease->borrowed = false;
    }
    if (lease->close_needed) {
        if (cam->close(cam->self)) return false;
        lease->close_needed = false;
    }
    if (lease->powered) {
        if (cam->set_power(cam->self, false)) return false;
        lease->powered = false;
    }
    return !pending;
}

void xt_camera_ack(Stream *io, unsigned ticket)
{
    media_session_t *s = io->owner;
    media_lock();
    atomic_store(&io->camera_ack, ticket);
    media_wake(MEDIA_CONTROL);
    if (s->video_starting) {
        s->video_status = XIAOTAI_MEDIA_OK;
        s->video_starting = false;
        while (s->phase == STARTING) media_wait_locked(MEDIA_CAMERA, XIAOTAI_WAIT_FOREVER);
    }
    media_unlock();
}

static xiaotai_media_status_t capture(Stream *s, CameraLease *lease)
{
    media_session_t *session = s->owner;
    const xiaotai_camera_t *cam = session->camera;
    const bool portrait = session->profile == XIAOTAI_H264_HD_PORTRAIT;
    const bool standard = session->profile == XIAOTAI_H264_HD_STANDARD;
    bool wait_key = true, retried = false;
    int64_t last_frame = 0;
    unsigned previous = 0;
    int64_t floor = 0, last = 0, requested = 0, black_at = 0;
    const xiaotai_camera_mode_t mode = session->mode;
    xiaotai_media_status_t status = XIAOTAI_MEDIA_OK;
    while (!atomic_load(&s->stopped) && !atomic_load(&s->draining)) {
        unsigned gate = atomic_load(&s->video_gate);
        int64_t now = xiaotai_time_us();
        if (previous != gate) {
            previous = gate;
            floor = last = last_frame = now;
            retried = false;
            wait_key = true;
            requested = black_at = 0;
        }
        if (!(gate & SEND) || (gate & PRIVATE)) {
            if (!xt_camera_close(lease)) return XIAOTAI_MEDIA_IO;
            if (gate != atomic_load(&s->video_gate) || atomic_load(&s->stopped)) continue;
#if defined(XIAOTAI_MEDIA_SCENE) && XIAOTAI_MEDIA_SCENE
            if (gate & OBSERVE) {
                status = xt_observe(s, gate, lease);
                if (status) return status;
                continue;
            }
#endif
            if (atomic_load(&s->camera_ack) != gate) xt_camera_ack(s, gate);
            if (!(gate & SEND)) {
                (void)xiaotai_signal_take(&s->camera_work, 100);
                continue;
            }
            if ((gate & SEND) && now >= black_at && !atomic_load(&s->video_ready)) {
                if (portrait)
                    publish(s, gate, black_720x960, sizeof(black_720x960), true, tick());
                else if (standard)
                    publish(s, gate, black_960x720, sizeof(black_960x720), true, tick());
                else
                    publish(s, gate, black_1280x720, sizeof(black_1280x720), true, tick());
                black_at = now + 66667;
            }
            int64_t left = black_at - xiaotai_time_us();
            (void)xiaotai_signal_take(&s->camera_work, left > 0 ? (uint32_t)((left + 999) / 1000) : 8);
            continue;
        }
        if (!lease->close_needed) {
            /* A close can block in the driver. Re-check intent in this loop
             * before powering up again, and keep the original deadline. */
            if (retried && now - last > PUBLISH_TIMEOUT_US) {
                status = XIAOTAI_MEDIA_IO;
                break;
            }
            xiaotai_err_t rc = cam->set_power(cam->self, true);
            if (rc) {
                if (atomic_load(&s->stopped) || gate != atomic_load(&s->video_gate)) continue;
                return media_error(rc);
            }
            lease->powered = true;
            if (atomic_load(&s->stopped) || gate != atomic_load(&s->video_gate)) {
                if (!xt_camera_close(lease)) return XIAOTAI_MEDIA_IO;
                continue;
            }
            rc = cam->open(cam->self, &mode);
            /* An existing session is never a partial open of ours. */
            lease->close_needed = rc != XIAOTAI_ERR_INVALID_STATE;
            if (rc) {
                if (!xt_camera_close(lease)) return XIAOTAI_MEDIA_IO;
                if (atomic_load(&s->stopped) || gate != atomic_load(&s->video_gate)) continue;
                return media_error(rc);
            }
            if (gate == atomic_load(&s->video_gate)) xt_camera_ack(s, gate);
            if (gate != atomic_load(&s->video_gate) || atomic_load(&s->stopped)) continue;
            /* The initial acknowledgement waits for audio startup. */
            now = last_frame = xiaotai_time_us();
            if (!retried) last = now;
        }
        if (atomic_exchange(&s->key, false) || (wait_key && now - requested >= 250000)) {
            wait_key = true;
            if (cam->request_keyframe) (void)cam->request_keyframe(cam->self);
            requested = now;
        }
        xiaotai_camera_frame_t *f = &lease->frame;
        int rc = cam->borrow(cam->self, f);
        now = xiaotai_time_us();
        if (!rc) {
            lease->borrowed = true;
            last_frame = now;
            bool key = f->key;
            if (f->format != mode.format || f->width != mode.width || f->height != mode.height ||
                f->captured_us < floor || f->captured_us > now + 50000 || now - f->captured_us > 500000 ||
                atomic_load(&s->video_ready)) {
                wait_key = true;
            } else if (!wait_key || key) {
                wait_key = !publish(s, gate, f->data, f->size, key, (uint32_t)(f->captured_us / 1000));
                if (!wait_key) last = now;
            }
            if (cam->release(cam->self, f)) return XIAOTAI_MEDIA_IO;
            lease->borrowed = false;
        } else if (rc != XIAOTAI_ERR_NOT_FOUND) {
            /* The driver may already have retired an access unit, including
             * on copy or return failure. Polling an empty source is benign. */
            if (!wait_key) requested = 0;
            wait_key = true;
            (void)xiaotai_signal_take(&s->camera_work, 10);
        }
        if (gate != atomic_load(&s->video_gate) || atomic_load(&s->stopped)) continue;
        if (rc == XIAOTAI_ERR_NOT_FOUND) {
            (void)xiaotai_signal_take(&s->camera_work, 2);
            if (gate != atomic_load(&s->video_gate) || atomic_load(&s->stopped)) continue;
        }
        if (now - last > PUBLISH_TIMEOUT_US) {
            status = XIAOTAI_MEDIA_IO;
            break;
        }
        /* Some sources acknowledge open but provide no frames after unmute.
         * Retry only a silent source once per send/privacy revision. A slow
         * consumer, a missing key or an old timestamp cannot trigger it. */
        if (rc == XIAOTAI_ERR_NOT_FOUND && !retried && now - last_frame >= REOPEN_GAP_US) {
            if (!xt_camera_close(lease)) return XIAOTAI_MEDIA_IO;
            retried = wait_key = true;
            floor = xiaotai_time_us();
            requested = 0;
        }
    }
    if (!xt_camera_close(lease)) return XIAOTAI_MEDIA_IO;
    return status;
}

void media_camera_task(void *arg)
{
    media_session_t *s = arg;
    CameraLease lease = {.device = s->camera};
    xiaotai_media_status_t rc = capture(s->stream, &lease);
    /* Report the first cleanup error even if the same worker can immediately
     * finish the rollback. Never acknowledge OFF or BLACK on that path. */
    if (lease.powered || lease.analysis) {
        rc = XIAOTAI_MEDIA_IO;
        stream_fail(s->stream, -EIO);
    }
    media_lock();
    bool initial = s->video_starting;
    if (initial) {
        s->video_status = rc ? rc : XIAOTAI_MEDIA_IO;
        s->video_starting = false;
        media_wake(MEDIA_CONTROL);
    }
    media_unlock();
    if (!initial && rc) stream_fail(s->stream, -EIO);
    if (lease.powered || lease.analysis) {
        for (unsigned retry = 0; retry < 3 && !xt_camera_close(&lease); ++retry)
            (void)xiaotai_signal_take(&s->stream->camera_work, 10u << retry);
    }
    if (!lease.powered && !lease.analysis) {
        media_finished(s);
        return;
    }
    /* A persistent device failure must not block stop or transfer a live
     * loan to the next worker. Fence camera admission before dropping the
     * final session reference. Only the static HAL and this stack survive. */
    atomic_store(&retiring, true);
    media_lock();
    --s->workers;
    media_wake(MEDIA_CONTROL);
    media_unlock();
    /* No session object (including camera_work) survives this fence. */
    while (!xt_camera_close(&lease)) (void)xiaotai_task_wait_notify(250);
    atomic_store(&retiring, false);
    xiaotai_task_exit();
}
