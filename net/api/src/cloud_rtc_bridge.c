// SPDX-License-Identifier: MIT
/* Generation pins, frame admission and transport callbacks. */
#include "cloud_rtc_run.h"
#include "cloud_rtc_internal.h"
#include "cloud_run_gate.h"

/* One backend per process. Global control state is guarded by g_lock rather
 * than bare exclusive atomics on ordinary BSS/external memory. */
static xiaotai_critical_t g_lock;
static bool g_lock_ready;
static bool occupied;

static void g_lock_ensure(void)
{
    if (!g_lock_ready) {
        xiaotai_critical_init(&g_lock);
        g_lock_ready = true;
    }
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor)) static void cloud_rtc_lock_ctor(void)
{
    g_lock_ensure();
}
#endif

bool cloud_rtc_acquire(void)
{
    g_lock_ensure();
    bool acquired = false;
    xiaotai_critical_enter(&g_lock);
    if (!occupied) {
        occupied = true;
        acquired = true;
    }
    xiaotai_critical_exit(&g_lock);
    return acquired;
}

void cloud_rtc_release(void)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    occupied = false;
    xiaotai_critical_exit(&g_lock);
}

static int run_bridge_get(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const int st = r->bridge_state;
    xiaotai_critical_exit(&r->lock);
    return st;
}

/* BUSINESS serializes binders. Publish options, formats and admission
 * together, including against inbound frames during bind and owner close. */
static xiaotai_err_t bind_bridge(Run *r, const Options *opt, xiaotai_media_audio_pair_t formats)
{
    xiaotai_critical_enter(&r->lock);
    xiaotai_err_t e = cloud_audio_check(formats, r->audio_caps, r->phase != STARTING);
    if (r->bridge_state != BRIDGE_OPEN || r->cancel || r->phase == CLOSING)
        e = XIAOTAI_ERR_BUSY;
    if (!e) {
        r->bridge = *opt;
        r->formats = formats;
        r->bridge_state = BRIDGE_BOUND;
    }
    xiaotai_critical_exit(&r->lock);
    return e;
}

#if CLOUD_VIDEO
/* One published run. Producers count admission failures under the existing
 * lane lock. Only the RTC owner touches the window and writes the log. */
typedef struct {
    uint32_t again, invalid, failed;
} VideoRejects;

static VideoRejects rejected;
static bool tx_unbound;
static struct {
    int64_t start_us, last_us;
    uint64_t bytes;
    uint32_t frames, busy, timeout, send_error;
    VideoRejects drops;
    bool active;
} tx;

static void video_tx_result(xiaotai_err_t err, size_t size)
{
    if (!tx.active) return;
    if (!err) {
        ++tx.frames;
        tx.bytes += size;
    } else if (err == XIAOTAI_ERR_BUSY) ++tx.busy;
    else if (err == XIAOTAI_ERR_TIMEOUT) ++tx.timeout;
    else ++tx.send_error;
}

static void video_tx_tick(bool pending, VideoRejects drops)
{
    const bool activity = pending || drops.again || drops.invalid || drops.failed;
    if (!tx.active && !activity) return;
    const int64_t now = xiaotai_time_us();
    if (now < 0 || now < tx.last_us) memset(&tx, 0, sizeof tx);
    if (now < 0) return;
    if (!tx.active) {
        if (!activity) return;
        tx.active = true;
        tx.start_us = now;
    }
    tx.last_us = now;
    tx.drops.again += drops.again;
    tx.drops.invalid += drops.invalid;
    tx.drops.failed += drops.failed;
    const uint64_t us = (uint64_t)(now - tx.start_us);
    if (us < 2000000ULL) return;
    const uint32_t lost = tx.drops.again + tx.drops.invalid + tx.drops.failed +
                          tx.busy + tx.timeout + tx.send_error;
    if (tx.frames || lost) {
        const uint64_t fps10 = tx.frames * 10000000ULL / us;
        XIAOTAI_LOGI("rtc", "uplink_h264: tx_fps=%lu.%lu bitrate_kbps=%llu frames=%lu bytes=%llu "
                     "drop=%lu drop_again=%lu drop_invalid=%lu drop_failed=%lu "
                     "drop_busy=%lu drop_timeout=%lu drop_send=%lu",
                     (unsigned long)(fps10 / 10), (unsigned long)(fps10 % 10),
                     (unsigned long long)(tx.bytes * 8000ULL / us), (unsigned long)tx.frames,
                     (unsigned long long)tx.bytes, (unsigned long)lost, (unsigned long)tx.drops.again,
                     (unsigned long)tx.drops.invalid, (unsigned long)tx.drops.failed,
                     (unsigned long)tx.busy, (unsigned long)tx.timeout, (unsigned long)tx.send_error);
    }
    /* Count the pending send in the next half-open window. Empty windows
     * disarm the clock until the next H.264 admission or rejection. */
    const bool active = pending || tx.frames || lost;
    memset(&tx, 0, sizeof tx);
    tx.active = active;
    tx.start_us = tx.last_us = now;
}

static bool lane_is_full(Run *r, const Lane *lane)
{
    xiaotai_critical_enter(&r->lock);
    const bool full = lane->full;
    xiaotai_critical_exit(&r->lock);
    return full;
}

static void lane_set_full(Run *r, Lane *lane, bool full)
{
    xiaotai_critical_enter(&r->lock);
    lane->full = full;
    xiaotai_critical_exit(&r->lock);
}

static bool lane_try_produce(Run *r, Lane *lane, const Frame *f)
{
    bool ok = false;
    xiaotai_critical_enter(&r->lock);
    if (!lane->producing) {
        lane->producing = true;
        ok = true;
    } else if (f->format == XIAOTAI_FRAME_H264) ++rejected.again;
    xiaotai_critical_exit(&r->lock);
    return ok;
}

#endif
static CloudRunGate frames = {.pins = CLOUD_RUN_BLOCKED};
static CloudRunGate live = {.pins = CLOUD_RUN_BLOCKED};
typedef void (*live_notify_fn)(void);
static live_notify_fn live_notify;

static Run *pin_run(CloudRunGate *gate)
{
    g_lock_ensure();
    return run_gate_pin(gate, &g_lock);
}

Run *cloud_rtc_pin_live(void) { return pin_run(&live); }
void cloud_rtc_unpin_live(void) { run_gate_unpin(&live, &g_lock); }

/* Caller holds r->lock. Generations cannot be reused across sessions.
 * Unlike frame admission, a hold may precede connection. */
static bool audio_control_open(Run *r, uint64_t generation)
{
    return r->generation == generation && r->bridge_state == BRIDGE_BOUND &&
           !r->cancel && !r->audio_q.retired && !session_draining(r->session);
}

/* Terminal for the bound generation, including any outstanding hold.
 * Leave the command lane alive for unsubscribe and end_session. */
static void retire_audio(uint64_t generation)
{
    Run *r = pin_run(&frames);
    if (!r) return;
    if (r->generation == generation) retire_uplink(r);
    run_gate_unpin(&frames, &g_lock);
}

xiaotai_err_t xiaotai_cloud_service_rtc_hold_audio(uint64_t generation, uint64_t *ticket)
{
    if (!generation || !ticket) return XIAOTAI_ERR_INVALID_ARG;
    Run *r = pin_run(&frames);
    if (!r) return XIAOTAI_ERR_INVALID_STATE;
    CloudAudioRing *q = &r->audio_q;
    xiaotai_err_t result = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_critical_enter(&r->lock);
    if (audio_control_open(r, generation)) {
        if (q->held) result = XIAOTAI_ERR_BUSY;
        else if (q->ticket != UINT64_MAX) {
            q->held = true;
            *ticket = ++q->ticket;
            result = XIAOTAI_OK;
        }
    }
    xiaotai_critical_exit(&r->lock);
    /* Producers cannot commit while held. Already popped frames are still
     * owned by the sender and must pass the final ticket check. */
#ifdef LIVE_PUMP_INTERLEAVING_TEST
    /* Model an owner preempting the lower priority controller before discard. */
    if (!result) live_pump_test_held_pending(cloud_audio_ring_pending(&r->lock, q));
#endif
    if (!result) cloud_audio_ring_discard(&r->lock, q, r->data->audio_slots);
    run_gate_unpin(&frames, &g_lock);
    return result;
}

xiaotai_err_t xiaotai_cloud_service_rtc_resume_audio(uint64_t generation, uint64_t ticket)
{
    if (!generation || !ticket) return XIAOTAI_ERR_INVALID_ARG;
    Run *r = pin_run(&frames);
    if (!r) return XIAOTAI_ERR_INVALID_STATE;
    CloudAudioRing *q = &r->audio_q;
    xiaotai_err_t result = XIAOTAI_ERR_INVALID_STATE;
    xiaotai_critical_enter(&r->lock);
    if (audio_control_open(r, generation) && q->held && q->ticket == ticket) {
        if (q->producing) result = XIAOTAI_ERR_BUSY;
        else {
            q->held = false;
            result = XIAOTAI_OK;
        }
    }
    xiaotai_critical_exit(&r->lock);
    run_gate_unpin(&frames, &g_lock);
    return result;
}

void cloud_rtc_live_notify(void)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_notify_fn fn = live_notify;
    xiaotai_critical_exit(&g_lock);
    if (fn)
        fn();
}

bool cloud_rtc_live_is_owner_thread(void)
{
    Run *r = pin_run(&live);
    if (!r)
        return false;
    xiaotai_critical_enter(&r->lock);
    const bool ready = r->owner_ready;
    xiaotai_critical_exit(&r->lock);
    bool is_owner = ready && xiaotai_task_is_current(&r->owner_task);
    run_gate_unpin(&live, &g_lock);
    return is_owner;
}

bool cloud_rtc_live_is_connected(uint64_t generation)
{
    if (!generation)
        return false;
    Run *r = pin_run(&live);
    if (!r)
        return false;
    xiaotai_critical_enter(&r->lock);
    const bool ok = !r->cancel && r->bridge_state == BRIDGE_BOUND && r->phase == CONNECTED;
    xiaotai_critical_exit(&r->lock);
    bool connected = r->generation == generation && ok && !session_draining(r->session);
    run_gate_unpin(&live, &g_lock);
    return connected;
}

bool cloud_rtc_live_is_stopping(uint64_t generation)
{
    if (!generation)
        return true;
    Run *r = pin_run(&live);
    if (!r)
        return true;
    xiaotai_critical_enter(&r->lock);
    const bool stop_flags = r->bridge_state == BRIDGE_CLOSED || r->cancel || r->done;
    xiaotai_critical_exit(&r->lock);
    bool stop = r->generation != generation || stop_flags || session_draining(r->session);
    run_gate_unpin(&live, &g_lock);
    return stop;
}

xiaotai_err_t cloud_rtc_live_bind(uint64_t generation,
                                  const xiaotai_cloud_media_bridge_options *options,
                                  CloudLiveUplink *out_uplink)
{
    if (out_uplink)
        *out_uplink = (CloudLiveUplink){.submit = NULL};
    if (!generation || !options || !out_uplink)
        return XIAOTAI_ERR_INVALID_ARG;
    Run *r = pin_run(&live);
    if (!r)
        return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_critical_enter(&r->lock);
    const bool ready = r->owner_ready;
    const bool done = r->done;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    const xiaotai_media_audio_pair_t formats = r->live_formats;
#endif
    xiaotai_critical_exit(&r->lock);
    xiaotai_err_t e;
    if (ready && xiaotai_task_is_current(&r->owner_task))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (r->generation != generation || done)
        e = XIAOTAI_ERR_INVALID_STATE;
    else
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        e = xiaotai_cloud_media_bridge_bind_audio_profile(r->session, generation, options, formats, &out_uplink->submit);
#else
        e = xiaotai_cloud_media_bridge_bind(r->session, generation, options, &out_uplink->submit);
#endif
    if (!e) out_uplink->retire_audio = retire_audio;
    run_gate_unpin(&live, &g_lock);
    return e;
}

void cloud_rtc_live_unbind(uint64_t generation)
{
    if (!generation)
        return;
    Run *r = pin_run(&live);
    if (!r)
        return;
    xiaotai_critical_enter(&r->lock);
    if (r->generation == generation && r->bridge_state == BRIDGE_BOUND &&
        !r->cancel && r->phase != CLOSING && !r->done) {
        r->bridge = (Options){.audio_stream = 0};
        r->formats = (xiaotai_media_audio_pair_t){.up = 0};
        r->bridge_state = BRIDGE_OPEN;
#if CLOUD_VIDEO
        rejected = (VideoRejects){0};
        tx_unbound = true;
#endif
    }
    xiaotai_critical_exit(&r->lock);
    run_gate_unpin(&live, &g_lock);
}

void cloud_rtc_live_set_notify(void (*notify)(void))
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_notify = notify;
    xiaotai_critical_exit(&g_lock);
}

#if CLOUD_VIDEO
_Static_assert(XIAOTAI_FRAME_H265 == 5 && XIAOTAI_RTC_VIDEO_H265 == 5, "HEVC frame tags");

static bool predictive(const Frame *f)
{
    return f->format == XIAOTAI_FRAME_H264 || f->format == XIAOTAI_FRAME_H265;
}

static bool valid_video(const Frame *f)
{
    if (f->format == XIAOTAI_FRAME_MJPEG)
        return f->key && f->size >= 4 && f->data[0] == 0xff && f->data[1] == 0xd8 &&
               f->data[f->size - 2] == 0xff && f->data[f->size - 1] == 0xd9;
    if (!predictive(f)) return false;
    /* Annex B framing only. Recovery requires all parameter sets before
     * the first random access picture. HEVC also needs a VPS. */
    const bool hevc = f->format == XIAOTAI_FRAME_H265;
    bool vps = !hevc, sps = false, pps = false, random_access = false, delta = false, start = false;
    size_t zeros = 0;
    for (size_t i = 0; i < f->size; i++) {
        uint8_t byte = f->data[i];
        if (!byte) {
            zeros++;
            continue;
        }
        if (byte == 1 && zeros >= 2) {
            if (++i == f->size || (f->data[i] & 128))
                return false;
            start = true;
            const unsigned nal = hevc ? (f->data[i] >> 1) & 63U : f->data[i] & 31U;
            if (hevc) {
                if (++i == f->size || !(f->data[i] & 7U)) return false;
                if (nal == 32) vps = true;
            } else if (!nal || nal >= 24) {
                return false;
            }
            if (nal == (hevc ? 33U : 7U)) sps = true;
            if (nal == (hevc ? 34U : 8U)) pps = true;
            if (hevc ? (nal >= 16 && nal <= 21) : nal == 5) {
                if (!vps || !sps || !pps) return false;
                random_access = true;
            }
            if (hevc ? nal <= 9 : nal == 1) delta = true;
        } else if (!start)
            return false;
        zeros = 0;
    }
    return f->key ? random_access && !delta : delta && !random_access;
}

/* Only an accepted random access picture with parameter sets
 * can start or restore a prediction chain. JPEG pictures are independent. */
static void video_result(bool *need_key, const Frame *f, Result result)
{
    if (result != XIAOTAI_FRAME_OK || !predictive(f))
        *need_key = true;
    else if (f->key)
        *need_key = false;
}
#endif

static bool stopping_ctx(void *ctx) { return stopping(ctx); }

#if CLOUD_VIDEO
static Result enqueue_video(Run *r, Lane *lane, const Frame *f)
{
    if (!valid_video(f))
        return XIAOTAI_FRAME_INVALID;
    xiaotai_critical_enter(&r->lock);
    const bool need_key = lane->need_key;
    const bool full = lane->full;
    const int64_t resume_us = lane->resume_us;
    xiaotai_critical_exit(&r->lock);
    /* AGAIN retires this picture and tells media_take to request a fresh
     * key. Don't copy stale IDRs into a queue that is still draining. */
    if (full || (need_key && !f->key) ||
        (predictive(f) && resume_us && xiaotai_time_us() < resume_us))
        return XIAOTAI_FRAME_AGAIN;
    uint8_t *copy = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, f->size);
    if (!copy)
        return XIAOTAI_FRAME_FAILED;
    memcpy(copy, f->data, f->size);
    if (stopping(r)) {
        xiaotai_mem_free(copy);
        return XIAOTAI_FRAME_INACTIVE;
    }
    lane->frame = (xiaotai_rtc_frame_t){
        .media = XIAOTAI_RTC_MEDIA_VIDEO,
        .stream = r->bridge.video_stream,
        .key = f->key, .timestamp_ms = f->timestamp_ms,
        .codec = f->format == XIAOTAI_FRAME_H265 ? XIAOTAI_RTC_VIDEO_H265 :
                 f->format == XIAOTAI_FRAME_H264 ? XIAOTAI_RTC_VIDEO_H264 : XIAOTAI_RTC_VIDEO_MJPEG};
    lane->data = copy;
    lane->size = f->size;
    return XIAOTAI_FRAME_OK;
}

#endif
static Result uplink(uint64_t generation, const Frame *f)
{
    if (!generation || !f || !f->data || !f->size || f->size > UINT32_MAX ||
        (f->format == XIAOTAI_FRAME_PCMA && (f->key || f->size != XIAOTAI_PCMA_UP_BYTES)))
        return XIAOTAI_FRAME_INVALID;
    Run *r = pin_run(&frames);
    if (!r)
        return XIAOTAI_FRAME_INACTIVE;
    Result result = XIAOTAI_FRAME_INACTIVE;
    xiaotai_critical_enter(&r->lock);
    const bool ready = !r->cancel && !r->audio_q.retired && r->bridge_state == BRIDGE_BOUND &&
                       r->phase == CONNECTED;
    xiaotai_critical_exit(&r->lock);
    if (generation == r->generation && ready && !session_draining(r->session) &&
        !xiaotai_task_is_current(&r->task)) {
        const bool is_video = f->format == XIAOTAI_FRAME_H264 || f->format == XIAOTAI_FRAME_MJPEG ||
                              f->format == XIAOTAI_FRAME_H265;
        if (!is_video) {
            if (!cloud_audio_up(r->formats.up, f))
                result = XIAOTAI_FRAME_INVALID;
            else if (!cloud_audio_ring_try_produce(&r->lock, &r->audio_q))
                result = XIAOTAI_FRAME_AGAIN;
            else {
                result = cloud_audio_ring_push_copy(&r->lock, &r->audio_q, r->data->audio_slots,
                                                    r->bridge.audio_stream, cloud_audio_codec(r->formats.up),
                                                    f, stopping_ctx, r);
                if (result == XIAOTAI_FRAME_OK) wake(r);
            }
#if CLOUD_VIDEO
        } else if (f->format == XIAOTAI_FRAME_H265 &&
                   !(r->video_codecs & XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_H265))) {
            result = XIAOTAI_FRAME_INVALID;
        } else if (!lane_try_produce(r, &r->video, f)) {
            result = XIAOTAI_FRAME_AGAIN;
        } else {
            result = enqueue_video(r, &r->video, f);
            /* Publish the prediction state and payload together. The owner
             * can now rearm a dropped IDR without waiting for a producer. */
            xiaotai_critical_enter(&r->lock);
            if (f->format == XIAOTAI_FRAME_H264) {
                if (result == XIAOTAI_FRAME_AGAIN) ++rejected.again;
                else if (result == XIAOTAI_FRAME_INVALID) ++rejected.invalid;
                else if (result == XIAOTAI_FRAME_FAILED) ++rejected.failed;
            }
            video_result(&r->video.need_key, f, result);
            if (result == XIAOTAI_FRAME_OK) r->video.full = true;
            r->video.producing = false;
            xiaotai_critical_exit(&r->lock);
            if (result == XIAOTAI_FRAME_OK) wake(r);
#else
        } else {
            result = XIAOTAI_FRAME_INVALID;
#endif
        }
    }
    run_gate_unpin(&frames, &g_lock);
    return result;
}

xiaotai_err_t xiaotai_cloud_media_bridge_bind(Session *s, uint64_t gen, const Options *opt,
                                              xiaotai_frame_sink_t *out)
{
    const xiaotai_media_audio_pair_t formats = {.up = XIAOTAI_AUDIO_UP_PCMA_8K, .down = XIAOTAI_AUDIO_DOWN_PCMA_8K};
    return xiaotai_cloud_media_bridge_bind_audio_profile(s, gen, opt, formats, out);
}

xiaotai_err_t xiaotai_cloud_media_bridge_bind_audio_profile(
    Session *s, uint64_t gen, const Options *opt, xiaotai_media_audio_pair_t formats,
    xiaotai_frame_sink_t *out)
{
    if (out)
        *out = NULL;
    if (!out || !opt || !gen ||
        cloud_audio_check(formats, (CloudAudioCaps){.fixed = false}, false) == XIAOTAI_ERR_INVALID_ARG)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    Run *r = s->rtc;
    if (!r || r->generation != gen || run_is_done(r))
        e = XIAOTAI_ERR_INVALID_STATE;
    else if (stopping(r) || xiaotai_task_is_current(&r->task))
        e = XIAOTAI_ERR_BUSY;
    else if (run_bridge_get(r) != BRIDGE_OPEN)
        e = stopping(r) ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_INVALID_STATE;
    else {
#ifdef CLOUD_INTERLEAVING_TEST
        extern void cloud_test_bind_window(void);
        cloud_test_bind_window();
#endif
        e = session_draining(s) ? XIAOTAI_ERR_BUSY : bind_bridge(r, opt, formats);
        if (!e)
            *out = uplink;
    }
    return cloud_leave(s, BUSINESS, e);
}

void cloud_rtc_on_subscription(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_media_t media,
                            uint8_t stream, bool remote, bool on)
{
    Run *r = ctx;
    if (!current(r, conn))
        return;
    if (media == XIAOTAI_RTC_MEDIA_AUDIO) {
        XIAOTAI_LOGI("rtc", "audio subscription stream_id=%u remote=%d on=%d", (unsigned)stream, remote, on);
        if (remote) {
            if (on) {
                const bool resumed = r->remote_audio_sub_seen && !r->remote_audio_subscribed;
                r->remote_audio_sub_seen = true;
                r->remote_audio_subscribed = true;
                r->remote_audio_stream = stream;
                r->remote_audio_mismatch_warned = false;
                xiaotai_critical_enter(&r->lock);
                const bool bound = r->bridge_state == BRIDGE_BOUND;
                const uint8_t tx_stream = r->bridge.audio_stream;
                xiaotai_critical_exit(&r->lock);
                if (bound && stream != tx_stream) {
                    r->remote_audio_mismatch_warned = true;
                    XIAOTAI_LOGW("rtc", "remote audio subscription stream mismatch: remote=%u tx=%u",
                                 (unsigned)stream, (unsigned)tx_stream);
                }
                if (resumed) {
                    XIAOTAI_LOGI("rtc", "remote audio uplink resumed stream_id=%u", (unsigned)stream);
                }
            } else if (!r->remote_audio_sub_seen || r->remote_audio_stream == stream) {
                r->remote_audio_sub_seen = true;
                r->remote_audio_subscribed = false;
                r->remote_audio_stream = stream;
            }
        }
        return;
    }
#if CLOUD_VIDEO
    if (media == XIAOTAI_RTC_MEDIA_VIDEO) {
        XIAOTAI_LOGI("rtc", "video subscription stream_id=%u remote=%d on=%d", (unsigned)stream, remote, on);
        if (remote && on)
            cloud_rtc_notify(ctx, conn, true, stream, 0, NULL, 0);
    }
#endif
}

void cloud_rtc_on_frame(void *ctx, xiaotai_rtc_conn_t conn, const xiaotai_rtc_frame_t *wire,
                     const uint8_t *data, size_t size)
{
    Run *r = ctx;
    if (!current(r, conn) || !wire)
        return;
    xiaotai_critical_enter(&r->lock);
    const bool bound = r->bridge_state == BRIDGE_BOUND;
    const bool ready = bound && r->phase == CONNECTED;
    const Options bridge = r->bridge;
    const xiaotai_audio_downlink_t down_fmt = r->formats.down;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    const bool can_stage = r->phase == DIALING || r->phase == CONNECTED;
    const xiaotai_audio_downlink_t down = bound ? down_fmt : r->live_formats.down;
#endif
    const bool audio_explicit = r->down_audio_explicit;
    const bool audio_sub = r->down_audio_subscribed;
    const uint8_t exp_stream = audio_explicit ? (uint8_t)r->down_audio_stream
                                              : bridge.audio_stream;
    xiaotai_critical_exit(&r->lock);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    if (wire->media == XIAOTAI_RTC_MEDIA_AUDIO && can_stage && r->turn) {
        CloudTurn *t = r->turn;
        if (t->closed || t->wait_begin || (audio_explicit && !audio_sub) ||
            wire->stream != (audio_explicit || bound ? exp_stream : 1U)) return;
        Frame early = {.data = data, .size = size, .timestamp_ms = wire->timestamp_ms, .key = wire->key};
        if (!cloud_audio_down(down, wire->codec, &early)) return;
        if (!ready || r->begin_pending || t->count || !t->admitted) {
            turn_hold(t, &early, wire->stream, wire->codec);
            return;
        }
    }
#endif
    if (!ready || !bridge.downlink)
        return;
    Frame f = {.data = data, .size = size, .timestamp_ms = wire->timestamp_ms, .key = wire->key};
    if (wire->media == XIAOTAI_RTC_MEDIA_AUDIO) {
        /* In RTC_LISTEN (live_view), a Web/H5 publisher's stream_id is independent of the
         * locally subscribed stream_id, so any audio stream passes once subscribed.
         * In RTC_DIAL (WeChat VoIP / AI / room / device call), keep exact stream matching. */
        const bool audio_match = audio_explicit
            ? (audio_sub && ((XIAOTAI_FEATURE_LIVE_VIEW && r->mode == RTC(LISTEN)) || wire->stream == exp_stream))
            : (wire->stream == exp_stream);
        if (!audio_match || !cloud_audio_down(down_fmt, wire->codec, &f)) {
            const uint32_t n = ++r->audio_rx_dropped;
            if (n <= 3U || (n % 100U) == 0U) {
                XIAOTAI_LOGW("rtc",
                             "audio rx drop count=%u mode=%d stream=%u explicit=%d sub=%d exp_stream=%u size=%u codec=%u key=%d",
                             (unsigned)n, (int)r->mode, (unsigned)wire->stream, (int)audio_explicit,
                             (int)audio_sub, (unsigned)exp_stream, (unsigned)size,
                             (unsigned)wire->codec, (int)wire->key);
            }
            return;
        }
        if (!r->audio_received) {
            r->audio_received = true;
            XIAOTAI_LOGI("rtc", "first audio rx stream_id=%u bytes=%u", (unsigned)wire->stream, (unsigned)size);
        }
        bridge.downlink(r->generation, &f);
#if CLOUD_VIDEO
    } else if (wire->media == XIAOTAI_RTC_MEDIA_VIDEO && wire->stream == bridge.video_stream) {
        const bool hevc = wire->codec == XIAOTAI_RTC_VIDEO_H265 &&
                          (r->video_codecs & XIAOTAI_RTC_VIDEO_BIT(XIAOTAI_RTC_VIDEO_H265));
        if (!data || !size || (r->down_need_key && !wire->key) ||
            (!hevc && wire->codec != XIAOTAI_RTC_VIDEO_H264 && wire->codec != XIAOTAI_RTC_VIDEO_MJPEG)) {
            r->down_need_key = true;
            return;
        }
        f.format = hevc ? XIAOTAI_FRAME_H265 :
                   wire->codec == XIAOTAI_RTC_VIDEO_H264 ? XIAOTAI_FRAME_H264 : XIAOTAI_FRAME_MJPEG;
        Result result = valid_video(&f) ? bridge.downlink(r->generation, &f) : XIAOTAI_FRAME_INVALID;
        video_result(&r->down_need_key, &f, result);
#endif
    }
}

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
/* Command events and xiaotai_run use the same FIFO. This marker passes
 * only after the business owner has processed the matching interrupt
 * and BEGIN. A late job cannot touch a retired Run or open a newer turn. */
static void begin_processed(void *ctx)
{
    Run *r = pin_run(&live);
    if (!r) return;
    xiaotai_critical_enter(&r->lock);
    bool match = r->begin_ticket == (uintptr_t)ctx;
    if (match) r->begin_ticket = 0;
    xiaotai_critical_exit(&r->lock);
    if (match) wake(r);
    run_gate_unpin(&live, &g_lock);
}

static void deliver_turn(Run *r)
{
    CloudTurn *t = r->turn;
    if (r->begin_pending) {
        if (!r->begin_queued) {
            static uintptr_t serial; /* one RTC owner */
            if (!++serial) ++serial;
            xiaotai_critical_enter(&r->lock);
            r->begin_ticket = serial;
            xiaotai_critical_exit(&r->lock);
            r->begin_queued = xiaotai_run(begin_processed, (void *)serial) == XIAOTAI_OK;
        }
        xiaotai_critical_enter(&r->lock);
        r->begin_pending = !r->begin_queued || r->begin_ticket != 0;
        xiaotai_critical_exit(&r->lock);
        if (r->begin_pending) {
            if (!left_ms(r->begin_deadline)) r->delivery_failed = true;
            return;
        }
    }
    if (t->count) {
        xiaotai_critical_enter(&r->lock);
        const bool ready = r->bridge_state == BRIDGE_BOUND && r->phase == CONNECTED;
        const bool subscribed = !r->down_audio_explicit || r->down_audio_subscribed;
        const uint8_t stream = r->down_audio_explicit ? (uint8_t)r->down_audio_stream : r->bridge.audio_stream;
        const xiaotai_frame_sink_t downlink = r->bridge.downlink;
        const xiaotai_audio_downlink_t down_fmt = r->formats.down;
        xiaotai_critical_exit(&r->lock);
        if (!ready) return;
        turn_submit(t, r->generation, subscribed ? downlink : NULL,
                    xiaotai_time_us(), stream, down_fmt);
    }
    if (!t->count && t->end_size) {
        cloud_rtc_notify(r, r->conn, false, 0, t->end_word, t->end_data, t->end_size);
        erase(t->end_data, t->end_size);
        t->end_size = 0;
    }
}
#endif

#if CLOUD_VIDEO
/* A local budget rejection happens after the producer has returned.
 * Leave audio running and pace new IDRs, never retry the borrowed frame.
 * The first pause is two 20 fps intervals, capped at the camera's 500 ms
 * key request interval. Keep immediate recovery for other SDK transients. */
static void video_send_result(Run *r, xiaotai_err_t err, int detail)
{
    Lane *lane = &r->video;
    const bool pressure = err == XIAOTAI_ERR_BUSY && !detail;
    const int64_t now = pressure ? xiaotai_time_us() : 0;
    xiaotai_critical_enter(&r->lock);
    if (err) lane->need_key = true;
    if (pressure) {
        const unsigned delay = lane->backoff_ms ? 2U * lane->backoff_ms : 100U;
        lane->backoff_ms = delay < 500U ? delay : 500U;
        lane->resume_us = now + 1000LL * lane->backoff_ms;
    } else {
        lane->backoff_ms = 0;
        lane->resume_us = 0;
    }
    xiaotai_critical_exit(&r->lock);
}

static void discard(Run *r, Lane *lane)
{
    if (lane_is_full(r, lane)) {
        xiaotai_mem_free(lane->data);
        lane->data = NULL;
        lane_set_full(r, lane, false);
    }
}

#endif
static void transmit_frame(Run *r, xiaotai_rtc_backend_t b, const uint64_t *audio,
                           const xiaotai_rtc_frame_t *frame, const uint8_t *data, size_t size)
{
    if (audio) {
        if (r->remote_audio_sub_seen && r->remote_audio_subscribed &&
            r->remote_audio_stream != frame->stream && !r->remote_audio_mismatch_warned) {
            r->remote_audio_mismatch_warned = true;
            XIAOTAI_LOGW("rtc", "remote audio subscription stream mismatch: remote=%u tx=%u",
                         (unsigned)r->remote_audio_stream, (unsigned)frame->stream);
        }
#if XIAOTAI_FEATURE_LIVE_VIEW
        /* In live_view (RTC_LISTEN), pause uplink audio if the peer explicitly
         * unsubscribed our uplink audio stream, and resume automatically on
         * re-subscribe; preserve immediate streaming until a remote sub arrives. */
        if (r->mode == RTC(LISTEN) && r->remote_audio_sub_seen && !r->remote_audio_subscribed &&
            r->remote_audio_stream == frame->stream) {
            return;
        }
#endif
    }
    if (audio) {
#ifdef LIVE_PUMP_INTERLEAVING_TEST
        live_pump_test_audio_window(2);
#endif
        xiaotai_critical_enter(&r->lock);
        const bool commit = audio_control_open(r, r->generation) && !r->audio_q.held &&
                            r->audio_q.ticket == *audio;
        xiaotai_critical_exit(&r->lock);
        if (!commit) return;
    }
    int detail = 0;
    xiaotai_err_t err = b.ops->send ? b.ops->send(b.self, r->conn, frame, data, size, &detail)
                                     : XIAOTAI_ERR_NOT_SUPPORTED;
    if (audio) {
        if (!r->audio_sent) {
            r->audio_sent = true;
            XIAOTAI_LOGI("rtc", "first audio tx stream_id=%u err=%d sdk=%d", (unsigned)frame->stream, (int)err, detail);
        }
        cloud_audio_tx_note(&r->audio_tx, frame->stream, err, detail,
                            r->remote_audio_subscribed, r->remote_audio_stream);
    }
#if CLOUD_VIDEO
    else if (!r->video_attempted) {
        r->video_attempted = true;
        XIAOTAI_LOGI("rtc", "first video tx rtc=%llu stream_id=%u bytes=%u sdk=%d err=%d",
                     (unsigned long long)r->generation, (unsigned)frame->stream, (unsigned)size, detail, (int)err);
    }
#endif
    /* Subscription may lag connection. Drop this frame without stalling the next one. */
    const bool transient = err == XIAOTAI_ERR_BUSY || err == XIAOTAI_ERR_TIMEOUT;
#if CLOUD_VIDEO
    if (!audio && frame->codec == XIAOTAI_RTC_VIDEO_H264) video_tx_result(err, size);
    if (!audio && ((transient && frame->codec != XIAOTAI_RTC_VIDEO_MJPEG) || (!err && frame->key)))
        video_send_result(r, err, detail);
#endif
    int64_t *warning = audio ? &r->next_send_warning : &r->next_video_warning;
    if (err && (!transient || !current(r, r->conn))) {
        XIAOTAI_LOGW("rtc", "send stopped stream_id=%u err=%d sdk=%d", (unsigned)frame->stream, (int)err, detail);
        r->delivery_failed = true;
    } else if (err && xiaotai_time_us() >= *warning) {
        *warning = after_ms(1000);
        XIAOTAI_LOGW("rtc", "frame dropped stream_id=%u err=%d sdk=%d", (unsigned)frame->stream, (int)err, detail);
    }
}

static void transmit_audio(Run *r, xiaotai_rtc_backend_t b)
{
    for (unsigned n = 0U; n < CLOUD_RTC_AUDIO_SLOTS && current(r, r->conn); ++n) {
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
        /* send() can deliver end_session inline before the connection ends. */
        if (r->turn && r->turn->closed) {
            cloud_audio_ring_discard(&r->lock, &r->audio_q, r->data->audio_slots);
            return;
        }
#endif
        CloudAudioSlot slot;
        uint64_t ticket;
        if (!cloud_audio_ring_pop(&r->lock, &r->audio_q, r->data->audio_slots, &slot, &ticket)) break;
        transmit_frame(r, b, &ticket, &slot.frame, slot.data, slot.size);
        xiaotai_mem_free(slot.data);
        cloud_rtc_live_notify();
    }
}

#if CLOUD_VIDEO
static void transmit_video(Run *r, xiaotai_rtc_backend_t b, Lane *lane)
{
    xiaotai_critical_enter(&r->lock);
    const bool full = lane->full;
    const VideoRejects drops = rejected;
    const bool reset = tx_unbound;
    rejected = (VideoRejects){0};
    tx_unbound = false;
    xiaotai_critical_exit(&r->lock);
    if (reset) memset(&tx, 0, sizeof tx);
    video_tx_tick(full && lane->frame.codec == XIAOTAI_RTC_VIDEO_H264, drops);
    if (!full || !current(r, r->conn)) return;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    if (r->turn && r->turn->closed) {
        discard(r, lane);
        return;
    }
#endif
    transmit_frame(r, b, NULL, &lane->frame, lane->data, lane->size);
    discard(r, lane);
    cloud_rtc_live_notify();
}

#endif
void cloud_rtc_transmit(Run *r, xiaotai_rtc_backend_t b)
{
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    if (r->turn && current(r, r->conn)) deliver_turn(r);
#endif
    transmit_audio(r, b);
#if CLOUD_VIDEO
    transmit_video(r, b, &r->video);
#endif
}

void cloud_rtc_frame_seal(Run *r)
{
    run_gate_seal(&frames, &g_lock);
    cloud_audio_ring_reset(&r->lock, &r->audio_q, r->data->audio_slots);
#if CLOUD_VIDEO
    discard(r, &r->video);
#endif
}

bool cloud_rtc_pending_tx(Run *r)
{
#if CLOUD_VIDEO
    if (lane_is_full(r, &r->video)) return true;
#endif
    return cloud_audio_ring_pending(&r->lock, &r->audio_q);
}

void cloud_rtc_frame_publish(Run *r)
{
#if CLOUD_VIDEO
    rejected = (VideoRejects){0};
    tx_unbound = false;
    memset(&tx, 0, sizeof tx);
#endif
    run_gate_publish(&frames, &g_lock, r, &r->pins_drained);
}

void cloud_rtc_live_publish(Run *r)
{
    run_gate_publish(&live, &g_lock, r, &r->pins_drained);
}

void cloud_rtc_live_unpublish(Run *r)
{
    (void)r;
    run_gate_seal(&live, &g_lock);
}
