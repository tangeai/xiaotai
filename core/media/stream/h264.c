// SPDX-License-Identifier: MIT
#include "stream_internal.h"
#include "black_h264.h"

enum { REOPEN_GAP_US = 550000, PUBLISH_TIMEOUT_US = 3000000 };

/* One published access unit at most. The sender's loan never pins a camera
 * buffer. On a gap resume on a fresh IDR, including after a privacy toggle. */
static bool publish(Stream *s, unsigned gate, const uint8_t *data, size_t size, bool key, uint32_t stamp)
{
    if (!data || !size || size > VIDEO_MAX || atomic_load(&s->video_ready) || gate != atomic_load(&s->video_gate)) return false;
    memcpy(s->picture, data, size);
    s->image = (xt_stream_packet_t){.data = s->picture, .size = size, .timestamp_ms = stamp,
        .generation = s->cfg.generation, .key = key};
    s->video_ticket = gate;
    atomic_store(&s->video_ready, true);
    return true;
}

static void close_camera(const xiaotai_camera_t *cam)
{
    (void)cam->close(cam->self);
    (void)cam->set_power(cam->self, false);
}

void xt_h264_capture(void *ctx)
{
    Stream *s = ctx;
    const xiaotai_camera_t *cam = s->camera;
    const bool portrait = s->cfg.four_three && xt_hal_camera_portrait();
    bool open = false, wait_key = true, retried = false;
    int64_t last_frame = 0;
    unsigned previous = 0;
    int64_t floor = 0, last = 0, requested = 0, black_at = 0;
    const xiaotai_camera_mode_t mode = {
        .width = s->cfg.four_three ? 960 : 1280, .height = 720, .fps = 15, .format = XIAOTAI_CAMERA_H264
    };
    while (!atomic_load(&s->stopped)) {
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
            if (open) { close_camera(cam); open = false; }
            if (!(gate & SEND)) atomic_store(&s->camera_off_ack,gate);
            if ((gate & SEND) && now >= black_at && !atomic_load(&s->video_ready)) {
                if (portrait)
                    publish(s, gate, black_720x960, sizeof(black_720x960), true, tick());
                else if (s->cfg.four_three)
                    publish(s, gate, black_960x720, sizeof(black_960x720), true, tick());
                else
                    publish(s, gate, black_1280x720, sizeof(black_1280x720), true, tick());
                black_at = now + 66667;
            }
            xiaotai_delay_ms(8);
            continue;
        }
        if (!open) {
            /* A close can block in the driver. Re-check intent in this loop
             * before powering up again, and keep the original deadline. */
            if (retried && now - last > PUBLISH_TIMEOUT_US) {
                stream_fail(s, -ETIMEDOUT);
                break;
            }
            const bool powered = !cam->set_power(cam->self, true);
            if (powered && (atomic_load(&s->stopped) || gate != atomic_load(&s->video_gate))) {
                (void)cam->set_power(cam->self, false);
                continue;
            }
            const xiaotai_err_t rc = powered ? cam->open(cam->self, &mode) : XIAOTAI_ERR_INVALID_STATE;
            if (rc) {
                if (powered) {
                    /* An existing session is never a partial open of ours. */
                    if (rc != XIAOTAI_ERR_INVALID_STATE) (void)cam->close(cam->self);
                    (void)cam->set_power(cam->self, false);
                }
                if (atomic_load(&s->stopped) || gate != atomic_load(&s->video_gate)) continue;
                stream_fail(s, -EIO);
                break;
            }
            open = true;
            now = last_frame = xiaotai_time_us();
            if (!retried) last = now;
            if (gate != atomic_load(&s->video_gate) || atomic_load(&s->stopped)) continue;
        }
        if (atomic_exchange(&s->key, false) || (wait_key && now - requested >= 250000)) {
            wait_key = true;
            if (cam->request_keyframe) (void)cam->request_keyframe(cam->self);
            requested = now;
        }
        xiaotai_camera_frame_t f;
        int rc = cam->borrow(cam->self, &f);
        now = xiaotai_time_us();
        if (!rc) {
            last_frame = now;
            bool key = f.key;
            if (f.captured_us < floor || f.captured_us > now + 50000 || now - f.captured_us > 500000 ||
                atomic_load(&s->video_ready)) {
                wait_key = true;
            } else if (!wait_key || key) {
                wait_key = !publish(s, gate, f.data, f.size, key, (uint32_t)(f.captured_us / 1000));
                if (!wait_key) last = now;
            }
            (void)cam->release(cam->self, &f);
        } else if (rc != XIAOTAI_ERR_NOT_FOUND) {
            /* The driver may already have retired an access unit, including
             * on copy or return failure. Polling an empty source is benign. */
            if (!wait_key) requested = 0;
            wait_key = true;
            xiaotai_delay_ms(10);
        }
        if (gate != atomic_load(&s->video_gate) || atomic_load(&s->stopped)) continue;
        if (now - last > PUBLISH_TIMEOUT_US) { stream_fail(s, -ETIMEDOUT); break; }
        /* Some sources acknowledge open but provide no frames after unmute.
         * Retry only a silent source once per send/privacy revision. A slow
         * consumer, a missing key or an old timestamp cannot trigger it. */
        if (rc == XIAOTAI_ERR_NOT_FOUND && !retried && now - last_frame >= REOPEN_GAP_US) {
            close_camera(cam);
            open = false;
            retried = wait_key = true;
            floor = xiaotai_time_us();
            requested = 0;
        }
    }
    if (open) close_camera(cam);
}
