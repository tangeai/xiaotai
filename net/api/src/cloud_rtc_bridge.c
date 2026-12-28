// SPDX-License-Identifier: MIT
/* Generation pins, frame admission and transport callbacks. */
#include "cloud_rtc_run.h"
#include "cloud_rtc_internal.h"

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

static bool lane_try_produce(Run *r, Lane *lane)
{
    bool ok = false;
    xiaotai_critical_enter(&r->lock);
    if (!lane->producing) {
        lane->producing = true;
        ok = true;
    }
    xiaotai_critical_exit(&r->lock);
    return ok;
}

/* One RTC backend, no context argument on a frame sink. Pin under g_lock
 * before reading the active pointer; closing the high bit drains producers. */
#define BLOCK_FRAME (1u << 31)
static unsigned pins = BLOCK_FRAME;
static Run *active;

#define LIVE_BLOCK (1u << 31)
typedef void (*live_notify_fn)(void);
static unsigned live_pins = LIVE_BLOCK;
static Run *live_run;
static live_notify_fn live_notify;

void cloud_rtc_frame_publish(Run *r)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    active = r;
    pins = 0u;
    xiaotai_critical_exit(&g_lock);
}

static Run *frame_pin(void)
{
    g_lock_ensure();
    Run *r = NULL;
    xiaotai_critical_enter(&g_lock);
    if (!(pins & BLOCK_FRAME)) {
        ++pins;
        r = active;
    }
    xiaotai_critical_exit(&g_lock);
    return r;
}

static void frame_unpin(void)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    Run *last = --pins == BLOCK_FRAME ? active : NULL;
    xiaotai_critical_exit(&g_lock);
    if (last) xiaotai_signal_give(&last->pins_drained);
}

static void frame_seal(Run *r)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    pins |= BLOCK_FRAME;
    const bool join = pins != BLOCK_FRAME;
    xiaotai_critical_exit(&g_lock);
    if (join) (void)xiaotai_signal_take(&r->pins_drained, XIAOTAI_WAIT_FOREVER);
    xiaotai_critical_enter(&g_lock);
    active = NULL;
    xiaotai_critical_exit(&g_lock);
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

static Run *live_pin(void)
{
    g_lock_ensure();
    Run *r = NULL;
    xiaotai_critical_enter(&g_lock);
    if (!(live_pins & LIVE_BLOCK)) {
        ++live_pins;
        r = live_run;
    }
    xiaotai_critical_exit(&g_lock);
    return r;
}

static void live_unpin(void)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    Run *last = --live_pins == LIVE_BLOCK ? live_run : NULL;
    xiaotai_critical_exit(&g_lock);
    if (last) xiaotai_signal_give(&last->pins_drained);
}

void cloud_rtc_live_publish(Run *r)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_run = r;
    live_pins = 0u;
    xiaotai_critical_exit(&g_lock);
}

void cloud_rtc_live_unpublish(Run *r)
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_pins |= LIVE_BLOCK;
    const bool join = live_pins != LIVE_BLOCK;
    xiaotai_critical_exit(&g_lock);
    if (join) (void)xiaotai_signal_take(&r->pins_drained, XIAOTAI_WAIT_FOREVER);
    xiaotai_critical_enter(&g_lock);
    live_run = NULL;
    xiaotai_critical_exit(&g_lock);
}

bool cloud_rtc_live_is_owner_thread(void)
{
    Run *r = live_pin();
    if (!r)
        return false;
    xiaotai_critical_enter(&r->lock);
    const bool ready = r->owner_ready;
    xiaotai_critical_exit(&r->lock);
    bool is_owner = ready && xiaotai_task_is_current(&r->owner_task);
    live_unpin();
    return is_owner;
}

bool cloud_rtc_live_is_connected(uint64_t generation)
{
    if (!generation)
        return false;
    Run *r = live_pin();
    if (!r)
        return false;
    xiaotai_critical_enter(&r->lock);
    const bool ok = !r->cancel && r->bridge_state == BRIDGE_BOUND && r->phase == CONNECTED;
    xiaotai_critical_exit(&r->lock);
    bool connected = r->generation == generation && ok && !session_draining(r->session);
    live_unpin();
    return connected;
}

bool cloud_rtc_live_is_stopping(uint64_t generation)
{
    if (!generation)
        return true;
    Run *r = live_pin();
    if (!r)
        return true;
    xiaotai_critical_enter(&r->lock);
    const bool stop_flags = r->bridge_state == BRIDGE_CLOSED || r->cancel || r->done;
    xiaotai_critical_exit(&r->lock);
    bool stop = r->generation != generation || stop_flags || session_draining(r->session);
    live_unpin();
    return stop;
}

xiaotai_err_t cloud_rtc_live_bind(uint64_t generation,
                                  const xiaotai_cloud_media_bridge_options *options,
                                  xiaotai_frame_sink_t *out_uplink)
{
    if (out_uplink)
        *out_uplink = NULL;
    if (!generation || !options || !out_uplink)
        return XIAOTAI_ERR_INVALID_ARG;
    Run *r = live_pin();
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
        e = xiaotai_cloud_media_bridge_bind_audio_profile(r->session, generation, options, formats, out_uplink);
#else
        e = xiaotai_cloud_media_bridge_bind(r->session, generation, options, out_uplink);
#endif
    live_unpin();
    return e;
}

void cloud_rtc_live_set_notify(void (*notify)(void))
{
    g_lock_ensure();
    xiaotai_critical_enter(&g_lock);
    live_notify = notify;
    xiaotai_critical_exit(&g_lock);
}

#if CLOUD_VIDEO
static bool valid_video(const Frame *f)
{
    if (f->format == XIAOTAI_FRAME_MJPEG)
        return f->key && f->size >= 4 && f->data[0] == 0xff && f->data[1] == 0xd8 &&
               f->data[f->size - 2] == 0xff && f->data[f->size - 1] == 0xd9;
    if (f->format != XIAOTAI_FRAME_H264)
        return false;
    /* Inspect Annex B framing only. An IDR without both parameter sets
     * cannot be the first picture after loss. */
    bool sps = false, pps = false, idr = false, delta = false, start = false;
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
            unsigned nal = f->data[i] & 31;
            if (!nal || nal >= 24)
                return false;
            if (nal == 7)
                sps = true;
            if (nal == 8)
                pps = true;
            if (nal == 5) {
                if (!sps || !pps)
                    return false;
                idr = true;
            }
            if (nal == 1)
                delta = true;
        } else if (!start)
            return false;
        zeros = 0;
    }
    return f->key ? idr && !delta : delta && !idr;
}

/* Only a successfully accepted H.264 IDR with parameter sets (valid_video)
 * can start or restore a prediction chain. JPEG pictures are independent. */
static void video_result(bool *need_key, const Frame *f, Result result)
{
    if (result != XIAOTAI_FRAME_OK || f->format != XIAOTAI_FRAME_H264)
        *need_key = true;
    else if (f->key)
        *need_key = false;
}
#endif

static Result enqueue(Run *r, Lane *lane, const Frame *f)
{
    bool audio = lane == &r->audio;
    if (!audio) {
#if CLOUD_VIDEO
        if (!valid_video(f))
            return XIAOTAI_FRAME_INVALID;
        xiaotai_critical_enter(&r->lock);
        const bool need_key = lane->need_key;
        const bool full = lane->full;
        xiaotai_critical_exit(&r->lock);
        if (full || (need_key && !f->key))
            return XIAOTAI_FRAME_AGAIN;
#else
        return XIAOTAI_FRAME_INVALID;
#endif
    } else if (lane_is_full(r, lane))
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
        .media = audio ? XIAOTAI_RTC_MEDIA_AUDIO : XIAOTAI_RTC_MEDIA_VIDEO,
        .stream = audio ? r->bridge.audio_stream : r->bridge.video_stream,
        .key = f->key, .timestamp_ms = f->timestamp_ms,
        .codec = audio ? cloud_audio_codec(r->formats.up) :
                 f->format == XIAOTAI_FRAME_H264 ? XIAOTAI_RTC_VIDEO_H264 : XIAOTAI_RTC_VIDEO_MJPEG};
    lane->data = copy;
    lane->size = f->size;
    return XIAOTAI_FRAME_OK;
}

static Result uplink(uint64_t generation, const Frame *f)
{
    if (!generation || !f || !f->data || !f->size || f->size > UINT32_MAX ||
        (f->format == XIAOTAI_FRAME_PCMA && (f->key || f->size != XIAOTAI_PCMA_UP_BYTES)))
        return XIAOTAI_FRAME_INVALID;
    Run *r = frame_pin();
    if (!r)
        return XIAOTAI_FRAME_INACTIVE;
    Result result = XIAOTAI_FRAME_INACTIVE;
    xiaotai_critical_enter(&r->lock);
    const bool ready = !r->cancel && r->bridge_state == BRIDGE_BOUND && r->phase == CONNECTED;
    xiaotai_critical_exit(&r->lock);
    if (generation == r->generation && ready && !session_draining(r->session) &&
        !xiaotai_task_is_current(&r->task)) {
        Lane *lane = f->format == XIAOTAI_FRAME_H264 || f->format == XIAOTAI_FRAME_MJPEG ? &r->video : &r->audio;
        if (lane == &r->audio && !cloud_audio_up(r->formats.up, f))
            result = XIAOTAI_FRAME_INVALID;
        else if (!lane_try_produce(r, lane))
            result = XIAOTAI_FRAME_AGAIN;
        else {
            result = enqueue(r, lane, f);
            /* Publish the prediction state and payload together. The owner
             * can now rearm a dropped IDR without waiting for a producer. */
            xiaotai_critical_enter(&r->lock);
#if CLOUD_VIDEO
            if (lane == &r->video)
                video_result(&lane->need_key, f, result);
#endif
            if (result == XIAOTAI_FRAME_OK) lane->full = true;
            lane->producing = false;
            xiaotai_critical_exit(&r->lock);
            if (result == XIAOTAI_FRAME_OK) wake(r);
        }
    }
    frame_unpin();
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
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    const bool can_stage = r->phase == DIALING || r->phase == CONNECTED;
    const xiaotai_audio_downlink_t down = bound ? r->formats.down : r->live_formats.down;
#endif
    const bool audio_explicit = r->down_audio_explicit;
    const bool audio_sub = r->down_audio_subscribed;
    const uint8_t exp_stream = audio_explicit ? (uint8_t)r->down_audio_stream
                                              : r->bridge.audio_stream;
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
    if (!ready || !r->bridge.downlink)
        return;
    Frame f = {.data = data, .size = size, .timestamp_ms = wire->timestamp_ms, .key = wire->key};
    if (wire->media == XIAOTAI_RTC_MEDIA_AUDIO) {
        /* In RTC_LISTEN (live_view), a Web/H5 publisher's stream_id is independent of the
         * locally subscribed stream_id, so any audio stream passes once subscribed.
         * In RTC_DIAL (WeChat VoIP / AI / room / device call), keep exact stream matching. */
        const bool audio_match = audio_explicit
            ? (audio_sub && ((XIAOTAI_FEATURE_LIVE_VIEW && r->mode == RTC(LISTEN)) || wire->stream == exp_stream))
            : (wire->stream == exp_stream);
        if (!audio_match || !cloud_audio_down(r->formats.down, wire->codec, &f)) {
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
        r->bridge.downlink(r->generation, &f);
#if CLOUD_VIDEO
    } else if (wire->media == XIAOTAI_RTC_MEDIA_VIDEO && wire->stream == r->bridge.video_stream) {
        if (!data || !size || (r->down_need_key && !wire->key) ||
            (wire->codec != XIAOTAI_RTC_VIDEO_H264 && wire->codec != XIAOTAI_RTC_VIDEO_MJPEG)) {
            r->down_need_key = true;
            return;
        }
        f.format = wire->codec == XIAOTAI_RTC_VIDEO_H264 ? XIAOTAI_FRAME_H264 : XIAOTAI_FRAME_MJPEG;
        Result result = valid_video(&f) ? r->bridge.downlink(r->generation, &f) : XIAOTAI_FRAME_INVALID;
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
    Run *r = live_pin();
    if (!r) return;
    xiaotai_critical_enter(&r->lock);
    bool match = r->begin_ticket == (uintptr_t)ctx;
    if (match) r->begin_ticket = 0;
    xiaotai_critical_exit(&r->lock);
    if (match) wake(r);
    live_unpin();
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
        bool ready = r->bridge_state == BRIDGE_BOUND && r->phase == CONNECTED;
        const bool subscribed = !r->down_audio_explicit || r->down_audio_subscribed;
        const uint8_t stream = r->down_audio_explicit ? (uint8_t)r->down_audio_stream : r->bridge.audio_stream;
        xiaotai_critical_exit(&r->lock);
        if (!ready) return;
        turn_submit(t, r->generation, subscribed ? r->bridge.downlink : NULL,
                    xiaotai_time_us(), stream, r->formats.down);
    }
    if (!t->count && t->end_size) {
        cloud_rtc_notify(r, r->conn, false, 0, t->end_word, t->end_data, t->end_size);
        erase(t->end_data, t->end_size);
        t->end_size = 0;
    }
}
#endif

static void discard(Run *r, Lane *lane)
{
    if (lane_is_full(r, lane)) {
        xiaotai_mem_free(lane->data);
        lane->data = NULL;
        lane_set_full(r, lane, false);
    }
}

static void transmit(Run *r, xiaotai_rtc_backend_t b, Lane *lane)
{
    if (!lane_is_full(r, lane) || !current(r, r->conn))
        return;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    if (r->turn && r->turn->closed) {
        discard(r, lane);
        return;
    }
#endif
    if (lane == &r->audio) {
        if (r->remote_audio_sub_seen && r->remote_audio_subscribed &&
            r->remote_audio_stream != lane->frame.stream && !r->remote_audio_mismatch_warned) {
            r->remote_audio_mismatch_warned = true;
            XIAOTAI_LOGW("rtc", "remote audio subscription stream mismatch: remote=%u tx=%u",
                         (unsigned)r->remote_audio_stream, (unsigned)lane->frame.stream);
        }
#if XIAOTAI_FEATURE_LIVE_VIEW
        /* In live_view (RTC_LISTEN), pause uplink audio if the peer explicitly
         * unsubscribed our uplink audio stream, and resume automatically on
         * re-subscribe; preserve immediate streaming until a remote sub arrives. */
        if (r->mode == RTC(LISTEN) && r->remote_audio_sub_seen && !r->remote_audio_subscribed &&
            r->remote_audio_stream == lane->frame.stream) {
            discard(r, lane);
            cloud_rtc_live_notify();
            return;
        }
#endif
    }
    int detail = 0;
    xiaotai_err_t err = b.ops->send ? b.ops->send(b.self, r->conn, &lane->frame, lane->data, lane->size, &detail)
                                     : XIAOTAI_ERR_NOT_SUPPORTED;
    if (lane->frame.media == XIAOTAI_RTC_MEDIA_AUDIO && !r->audio_sent) {
        r->audio_sent = true;
        XIAOTAI_LOGI("rtc", "first audio tx stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
    }
    if (lane == &r->audio) {
        if (err == XIAOTAI_OK) ++r->tx_audio_ok;
        else ++r->tx_audio_err;
        r->tx_audio_last_sdk = detail;
        const int64_t now = xiaotai_time_us();
        if (!r->next_audio_tx_summary) r->next_audio_tx_summary = now + 2000000LL;
        if (now >= r->next_audio_tx_summary) {
            r->next_audio_tx_summary = now + 2000000LL;
            XIAOTAI_LOGD("rtc",
                         "audio tx summary stream_id=%u tx_audio_ok=%u tx_audio_err=%u last_sdk=%d "
                         "remote_audio_sub=%d remote_stream=%u",
                         (unsigned)lane->frame.stream, (unsigned)r->tx_audio_ok, (unsigned)r->tx_audio_err,
                         r->tx_audio_last_sdk, r->remote_audio_subscribed ? 1 : 0,
                         (unsigned)r->remote_audio_stream);
            r->tx_audio_ok = 0;
            r->tx_audio_err = 0;
        }
    }
#if CLOUD_VIDEO
    if (lane == &r->video && !r->video_attempted) {
        r->video_attempted = true;
        XIAOTAI_LOGI("rtc", "first video tx rtc=%llu stream_id=%u bytes=%u sdk=%d err=%d",
                     (unsigned long long)r->generation, (unsigned)lane->frame.stream,
                     (unsigned)lane->size, detail, (int)err);
    }
#endif
    /* Subscription may lag connection. Drop this frame without stalling the next one. */
    const bool transient = err == XIAOTAI_ERR_BUSY || err == XIAOTAI_ERR_TIMEOUT;
#if CLOUD_VIDEO
    if (transient && lane->frame.codec == XIAOTAI_RTC_VIDEO_H264) {
        xiaotai_critical_enter(&r->lock);
        lane->need_key = true;
        xiaotai_critical_exit(&r->lock);
    }
#endif
    int64_t *warning = lane == &r->video ? &r->next_video_warning : &r->next_send_warning;
    if (err && (!transient || !current(r, r->conn))) {
        XIAOTAI_LOGW("rtc", "send stopped stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
        r->delivery_failed = true;
    } else if (err && xiaotai_time_us() >= *warning) {
        *warning = after_ms(1000);
        XIAOTAI_LOGW("rtc", "frame dropped stream_id=%u err=%d sdk=%d", (unsigned)lane->frame.stream, (int)err, detail);
    }
    discard(r, lane);
    cloud_rtc_live_notify();
}

void cloud_rtc_transmit(Run *r, xiaotai_rtc_backend_t b)
{
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    if (r->turn && current(r, r->conn)) deliver_turn(r);
#endif
    transmit(r, b, &r->audio);
#if CLOUD_VIDEO
    transmit(r, b, &r->video);
#endif
}

void cloud_rtc_frame_seal(Run *r)
{
    frame_seal(r);
    discard(r, &r->audio);
#if CLOUD_VIDEO
    discard(r, &r->video);
#endif
}
