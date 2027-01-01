// SPDX-License-Identifier: MIT
#include "cloud_rtc_owner.h"
#if XIAOTAI_CLOUD_TIRTC
#include "xiaotai/rtc_tirtc.h"
enum {
    CLOUD_RTC_VIDEO_POOL_SLOTS = 2U,
    CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL = 65536U,
    CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL = 131072U,
};
_Static_assert(CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL <= XIAOTAI_RTC_TIRTC_VIDEO_FRAME_MAX,
               "external video pool slot must fit TiRTC video frame limit");
#endif

static uint64_t highest;

static bool run_is_cancelled(Run *r)
{
    xiaotai_critical_enter(&r->lock);
    const bool cancel = r->cancel;
    xiaotai_critical_exit(&r->lock);
    return cancel;
}

#if XIAOTAI_CLOUD_TIRTC
static void backend_wake(void *ctx)
{
    /* A no-progress poll may synchronously rearm itself. Only external
     * producers should interrupt the owner's timed wait. */
    Run *r = ctx;
    if (!r || (r->owner_ready && xiaotai_task_is_current(&r->owner_task))) return;
    wake(r);
}
#endif

static xiaotai_rtc_backend_t backend(Run *r)
{
#if XIAOTAI_CLOUD_TIRTC
    /* The pool is lent by this generation through backend uninit. */
    return xiaotai_rtc_tirtc(
        &(xiaotai_rtc_tirtc_config_t){
            .wake = backend_wake,
            .wake_ctx = r,
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
            .opus_16k = true,
#endif
            .accept_inbound = r->mode == RTC(LISTEN),
            .video_pool = r->pool
                ? (xiaotai_rtc_tirtc_video_pool_t){r->pool, CLOUD_RTC_VIDEO_POOL_SLOTS, r->pool_frame_bytes}
                : (xiaotai_rtc_tirtc_video_pool_t){.storage = NULL}});
#else
    (void)r;
    return (xiaotai_rtc_backend_t){.ops = NULL};
#endif
}

/* The one backend owner holds cloud_rtc_acquire through uninit. Only
 * that task, including its inline upcalls, touches these IDs. */
static xiaotai_rtc_conn_t closing_ids[XIAOTAI_RTC_LINKS_MAX + 1];
static unsigned closing_count;
static bool awaiting_answer;

/* Only the backend owner and its inline upcalls enter here. Snapshot before
 * another event in this poll, deadline mapping or cleanup can erase detail. */
static struct {
    const char *source;
    int64_t at_us;
    int error, detail;
} dial_stop;

static void capture_dial_stop(Run *r, int detail, xiaotai_err_t error)
{
    const int phase = run_phase_get(r);
    if (dial_stop.source || (phase != DIALING && phase != STARTING)) return;
    dial_stop.at_us = xiaotai_time_us();
    dial_stop.error = error;
    dial_stop.detail = detail;
    dial_stop.source = run_is_cancelled(r) || session_draining(r->session) ? "owner_stop" :
        r->expired || (r->result == XIAOTAI_ERR_TIMEOUT && dial_stop.at_us >= r->deadline) ?
        (phase == DIALING ? "dial_timeout" : "start_timeout") :
        error ? "backend_error" : r->end_reason == XIAOTAI_RTC_END_REMOTE ? "peer_hangup" : "closed";
}

static unsigned conn_index(const xiaotai_rtc_conn_t *ids, unsigned n, xiaotai_rtc_conn_t conn)
{
    for (unsigned i = 0; i < n; ++i)
        if (ids[i] == conn) return i;
    return n;
}

static void forget_conn(xiaotai_rtc_conn_t *ids, unsigned *n, xiaotai_rtc_conn_t conn)
{
    const unsigned i = conn_index(ids, *n, conn);
    if (i < *n) ids[i] = ids[--*n];
}

static void system_event(void *ctx, xiaotai_rtc_system_t event, int detail)
{
    Run *r = ctx;
    if (event == XIAOTAI_RTC_SYSTEM_STARTED) {
        if (!r->started && !left_ms(r->deadline)) r->expired = true;
        r->started = true;
    } else {
        /* Check before clearing the handle: a timely result can precede
         * STOPPED in the very same poll, before drive advances the phase. */
        if (r->attempt != RETIRING_DIAL && !r->ended && !run_is_cancelled(r)) {
            int phase = run_phase_get(r);
            if (((phase == STARTING && !r->started) || (phase == DIALING && !r->conn)) &&
                !left_ms(r->deadline))
                r->expired = true;
            r->result = XIAOTAI_FAIL;
            capture_dial_stop(r, detail, r->result);
        }
        if (r->attempt != RETIRING_DIAL) {
            run_bridge_set(r, BRIDGE_CLOSED);
            cloud_rtc_live_notify();
        }
        r->stopped = true;
        r->conn = 0;
        r->reject_count = 0;
        closing_count = 0;
        awaiting_answer = false;
    }
}

static xiaotai_err_t reason_error(xiaotai_rtc_end_t reason)
{
    if (reason == XIAOTAI_RTC_END_TIMEOUT) return XIAOTAI_ERR_TIMEOUT;
    if (reason == XIAOTAI_RTC_END_LOCAL || reason == XIAOTAI_RTC_END_REMOTE) return XIAOTAI_OK;
    return XIAOTAI_FAIL;
}

static void inbound(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    if (!conn || conn_index(closing_ids, closing_count, conn) < closing_count) return;
    if (r->mode == RTC(LISTEN) && !r->stopped && !r->ended && !stopping(r) && !r->conn) {
        r->conn = conn;
        return;
    }
    XIAOTAI_LOGW("rtc", "rejecting extra inbound conn=%llu mode=%d active=%llu stopped=%d ended=%d gen=%llu",
                 (unsigned long long)conn, (int)r->mode, (unsigned long long)r->conn,
                 (int)r->stopped, (int)r->ended, (unsigned long long)r->generation);
    if (r->stopped || conn == r->conn || conn_index(r->reject_conns, r->reject_count, conn) < r->reject_count) return;
    if (r->reject_count < sizeof r->reject_conns / sizeof r->reject_conns[0])
        r->reject_conns[r->reject_count++] = conn;
    else
        XIAOTAI_LOGW("rtc", "reject queue full gen=%llu", (unsigned long long)r->generation);
}

static void connected(void *ctx, uint32_t request, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason,
                      int detail)
{
    Run *r = ctx;
    if (request != (uint32_t)r->attempt) {
        if (conn && r->mode == RTC(DIAL) && conn != r->conn) inbound(ctx, conn);
        return;
    }
    if (r->mode != RTC(DIAL) || r->stopped || r->conn ||
        conn_index(closing_ids, closing_count, conn) < closing_count) return;
    awaiting_answer = false;
    /* Keep even a late handle for disconnect. Timestamp the upcall, not
     * the return of poll, which can deliver other events in the same batch. */
    if (!left_ms(r->deadline)) r->expired = true;
    r->conn = conn;
    if (!conn) {
        r->ended = true;
        r->end_reason = reason;
        r->result = reason_error(reason);
        capture_dial_stop(r, detail, r->result);
    }
}

static void disconnect_once(Run *r, xiaotai_rtc_backend_t b, xiaotai_rtc_conn_t conn)
{
    if (!b.ops->disconnect || conn_index(closing_ids, closing_count, conn) < closing_count) return;
    /* Register before the downcall: CLOSED or STOPPED can run inline. */
    if (closing_count < sizeof closing_ids / sizeof closing_ids[0])
        closing_ids[closing_count++] = conn;
    else
        XIAOTAI_LOGW("rtc", "close tracking full gen=%llu", (unsigned long long)r->generation);
    int detail = 0;
    const xiaotai_err_t err = b.ops->disconnect(b.self, conn, &detail);
    if (err) {
        forget_conn(closing_ids, &closing_count, conn);
        XIAOTAI_LOGW("rtc", "disconnect conn=%llu failed err=%d sdk=%d gen=%llu",
                     (unsigned long long)conn, (int)err, detail, (unsigned long long)r->generation);
    }
}

static void disconnect_rejected(Run *r, xiaotai_rtc_backend_t b)
{
    while (r->reject_count) {
        const xiaotai_rtc_conn_t extra = r->reject_conns[--r->reject_count];
        if (extra != r->conn) disconnect_once(r, b, extra);
    }
}

static void ended(void *ctx, xiaotai_rtc_conn_t conn, xiaotai_rtc_end_t reason, int detail)
{
    Run *r = ctx;
    if (conn && r->conn == conn) {
        run_bridge_set(r, BRIDGE_CLOSED);
        cloud_rtc_live_notify();
        r->ended = true;
        r->end_reason = reason;
        r->result = reason_error(reason);
        capture_dial_stop(r, detail, r->result);
    }
}

static void closed(void *ctx, xiaotai_rtc_conn_t conn)
{
    Run *r = ctx;
    forget_conn(closing_ids, &closing_count, conn);
    forget_conn(r->reject_conns, &r->reject_count, conn);
    if (conn && r->conn == conn) {
        run_bridge_set(r, BRIDGE_CLOSED);
        cloud_rtc_live_notify();
        r->conn = 0;
        r->ended = true;
    }
}

static xiaotai_cloud_service_rtc_end_reason end_reason(Run *r)
{
    if (r->result == XIAOTAI_ERR_TIMEOUT) return RTC(END_TIMEOUT);
    if (r->delivery_failed) return RTC(END_FAILED);
    switch (r->end_reason) {
    case XIAOTAI_RTC_END_LOCAL: return RTC(END_LOCAL);
    case XIAOTAI_RTC_END_REMOTE: return RTC(END_REMOTE);
    case XIAOTAI_RTC_END_REFUSED: return RTC(END_REFUSED);
    case XIAOTAI_RTC_END_FAILED: return RTC(END_FAILED);
    default:
        if (r->result) return RTC(END_FAILED);
        return run_is_cancelled(r) || session_draining(r->session) ? RTC(END_LOCAL) : RTC(END_UNKNOWN);
    }
}

static xiaotai_err_t emit(Run *r, State state)
{
    xiaotai_cloud_service_rtc_event event = {
        .generation = r->generation, .state = state, .result = state == RTC(ENDED) ? r->result : XIAOTAI_OK};
    if (state == RTC(ENDED)) {
        const xiaotai_cloud_service_rtc_ended_event detail = {.event = event, .reason = end_reason(r)};
        (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC_ENDED_DETAIL, NULL, &detail, sizeof detail);
    }
    return mapped(xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &event, sizeof event));
}

static void drive(Run *r, xiaotai_rtc_backend_t b)
{
    int detail = 0;
    int64_t probe_deadline = 0;
    while (!stopping(r)) {
        if (r->started && !r->delivery_failed)
            cloud_rtc_execute(r, b);
        unsigned progress = b.ops->poll ? b.ops->poll(b.self) : 0;
        disconnect_rejected(r, b);
        if (r->expired) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        if (r->stopped || r->ended || stopping(r))
            break;
        int phase = run_phase_get(r);
        if (phase == STARTING && r->started) {
            /* Backend capabilities are borrowed on the owner only. Publish
             * a value snapshot before making this generation ready. */
            const xiaotai_rtc_caps_t *backend = b.ops->caps ? b.ops->caps(b.self) : NULL;
            const CloudAudioCaps caps = cloud_audio_caps(backend);
            xiaotai_critical_enter(&r->lock);
            r->audio_caps = caps;
            r->video_codecs = backend && backend->video ? backend->video_codecs : 0;
            r->phase = READY;
            xiaotai_critical_exit(&r->lock);
            if ((r->result = emit(r, RTC(READY))))
                break;
            continue;
        }
        if ((phase == PENDING || phase == DIALING) && !outgoing_current(r)) break;
        if (phase == PENDING || (phase == DIALING && r->attempt == SECOND_DIAL &&
                                 r->started && !awaiting_answer && !r->conn)) {
#if XIAOTAI_FEATURE_WECHAT
            if (r->invitation) XIAOTAI_LOGI("rtc", "WHIP READY rtc=%llu", (unsigned long long)r->generation);
#endif
            run_phase_set(r, DIALING);
            if (phase == PENDING) r->deadline = after_ms(r->session->data->opts.http_ms);
            if (stopping(r)) break;
            if (!left_ms(r->deadline)) {
                r->result = XIAOTAI_ERR_TIMEOUT;
                break;
            }
            xiaotai_err_t (*dial)(void *, const char *, const char *, uint32_t, int *) =
                r->device ? b.ops->connect : b.ops->connect_service;
            if (r->outgoing_voip && !r->device && r->attempt == FIRST_DIAL)
                probe_deadline = after_ms(5500);
            awaiting_answer = true;
            xiaotai_err_t e = dial ? dial(b.self, r->data->access.peer, r->data->access.token, r->attempt, &detail)
                                   : XIAOTAI_FAIL;
            if (e) {
                awaiting_answer = false;
                r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
                capture_dial_stop(r, detail, e);
                break;
            }
            continue;
        }
        if (r->conn && (phase == DIALING || (phase == READY && r->mode == RTC(LISTEN)))) {
#if XIAOTAI_FEATURE_ROOM
            r->join_deadline = after_ms(10000);
#endif
            run_phase_set(r, CONNECTED);
#if XIAOTAI_FEATURE_WECHAT
            if (r->invitation) XIAOTAI_LOGI("rtc", "WHIP CONNECTED rtc=%llu", (unsigned long long)r->generation);
#endif
            if ((r->result = emit(r, RTC(CONNECTED))))
                break;
            cloud_rtc_live_notify();
        } else if ((phase == STARTING || phase == DIALING) && !left_ms(r->deadline)) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        /* Only on_connected completes a pending request, regardless of backend. */
        if (probe_deadline && awaiting_answer && !r->delivery_failed && !left_ms(probe_deadline)) {
            r->attempt = RETIRING_DIAL;
            if (b.ops->cancel && !b.ops->cancel(b.self, FIRST_DIAL)) awaiting_answer = false;
            break;
        }
        if (run_phase_get(r) == CONNECTED) {
            cloud_rtc_flush_early(r, false);
            if (!r->delivery_failed)
                cloud_rtc_execute(r, b);
            cloud_rtc_hw_send_defaults(r, b);
#if XIAOTAI_FEATURE_ROOM
            cloud_rtc_request_snapshot(r, b);
#endif
            cloud_rtc_transmit(r, b);
        }
        if (r->delivery_failed || stopping(r))
            break;
        const bool pending_tx = run_phase_get(r) == CONNECTED && cloud_rtc_pending_tx(r);
        if (!progress && !pending_tx) {
            const uint32_t left = phase == DIALING && !r->conn ? left_ms(r->deadline) : 20;
            (void)xiaotai_signal_take(&r->wake, left < 20 ? left : 20);
        }
    }
}

static void drain(Run *r, xiaotai_rtc_backend_t b)
{
    /* A late answer and all rejected links share one grace period. Only
     * STOPPED permits uninit, even after the grace period has elapsed. */
    int64_t deadline = after_ms(250);
    if (awaiting_answer && r->outgoing_voip && r->deadline < deadline) deadline = r->deadline;
    bool stopping_sent = false;
    while (!r->stopped) {
        if (r->conn) {
            const xiaotai_rtc_conn_t conn = r->conn;
            r->conn = 0;
            disconnect_once(r, b, conn);
        }
        disconnect_rejected(r, b);
        if (r->stopped) break;
        const bool waiting = (awaiting_answer || closing_count) && left_ms(deadline);
        if (!stopping_sent && !waiting) {
            int detail = 0;
            stopping_sent = !b.ops->stop(b.self, &detail);
        }
        if (!r->stopped && b.ops->poll) b.ops->poll(b.self);
        if (r->stopped || r->conn || r->reject_count) continue;
        /* Yield on re-armed polls and rejected stops, never past the grace period. */
        const uint32_t left = waiting ? left_ms(deadline) : 20;
        if (waiting && (!left || (!awaiting_answer && !closing_count))) continue;
        (void)xiaotai_signal_take(&r->wake, left < 20 ? left : 20);
    }
    b.ops->uninit(b.self);
}

static void owner(void *arg)
{
    Run *r = arg;
    closing_count = 0;
    dial_stop.source = NULL;
    awaiting_answer = false;
    if (xiaotai_task_borrow_current(&r->owner_task) == XIAOTAI_OK) {
        xiaotai_critical_enter(&r->lock);
        r->owner_ready = true;
        xiaotai_critical_exit(&r->lock);
    }
    /* Login owns this identity copy. Login replacement and session release
     * both require done, so the owner can borrow it without taking the gate. */
    Session *s = r->session;
#if XIAOTAI_CLOUD_TIRTC && CLOUD_VIDEO
    if (r->pool_frame_bytes)
        r->pool = xiaotai_mem_alloc(XIAOTAI_MEM_BULK,
                                    (size_t)CLOUD_RTC_VIDEO_POOL_SLOTS * r->pool_frame_bytes);
    if (!r->pool && r->pool_frame_bytes > CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL) {
        r->pool_frame_bytes = CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL;
        r->pool = xiaotai_mem_alloc(XIAOTAI_MEM_BULK,
                                    (size_t)CLOUD_RTC_VIDEO_POOL_SLOTS * r->pool_frame_bytes);
    }
#endif
    xiaotai_rtc_backend_t b = backend(r);
    const xiaotai_rtc_start_t options = start_options(s);
    xiaotai_rtc_upcalls_t up = {.ctx = r,
                                .on_system = system_event,
                                .on_connected = connected,
                                .on_inbound = inbound,
                                .on_closed = closed,
                                .on_frame = cloud_rtc_on_frame,
                                .on_subscription = cloud_rtc_on_subscription,
                                .on_command = cloud_rtc_on_command,
#if CLOUD_VIDEO
                                .on_key_request = cloud_rtc_on_key,
#endif
                                .on_ended = ended};
    int detail = 0;
    r->deadline = after_ms(s->data->opts.http_ms);
    r->attempt = FIRST_DIAL;
    xiaotai_err_t e;
    for (;;) {
        e = b.ops ? b.ops->start(b.self, &options, &up, &detail) : XIAOTAI_FAIL;
        if (e) {
            r->result = left_ms(r->deadline) ? mapped(e) : XIAOTAI_ERR_TIMEOUT;
            break;
        }
        drive(r, b);
        if (r->attempt != RETIRING_DIAL) break;
        /* Even without pending cancellation, STOPPED/uninit retires the
         * first request. Retain ownership and the original deadline. */
        drain(r, b);
        if (!outgoing_current(r) || stopping(r)) break;
        if (!left_ms(r->deadline)) {
            r->result = XIAOTAI_ERR_TIMEOUT;
            break;
        }
        r->attempt = SECOND_DIAL;
        r->started = r->stopped = false;
        XIAOTAI_LOGW("rtc", "WHIP retry rtc=%llu remaining_ms=%u",
                     (unsigned long long)r->generation, (unsigned)left_ms(r->deadline));
    }
    capture_dial_stop(r, e ? detail : 0, e);
    if (dial_stop.source) {
        const int64_t start = r->deadline - (int64_t)s->data->opts.http_ms * 1000;
        XIAOTAI_LOGW("rtc", "dial_stop=%s rtc=%llu elapsed_ms=%lld at_us=%lld result=%d backend=%d detail=%d",
                     dial_stop.source, (unsigned long long)r->generation, (long long)((dial_stop.at_us - start) / 1000),
                     (long long)dial_stop.at_us, (int)r->result, dial_stop.error, dial_stop.detail);
    }

    /* A peer can send a final command and hang up in the very batch
     * that establishes the connection. Preserve that prefix before ENDED,
     * without reopening outbound admission for the already closed link. */
    if ((r->count || r->data->hw_early.count) && !r->expired && !r->delivery_failed && (r->ended || r->stopped) &&
        !run_is_cancelled(r) && !session_draining(s)) {
        if ((run_phase_get(r) == STARTING && emit(r, RTC(READY))) || emit(r, RTC(CONNECTED)))
            r->delivery_failed = true;
        cloud_rtc_flush_early(r, true);
    }
    cloud_rtc_seal(r);
#if XIAOTAI_FEATURE_WECHAT
    if (!e && r->attempt != RETIRING_DIAL) cloud_rtc_hangup_voip(r, b);
#endif
    if (r->delivery_failed) r->result = XIAOTAI_FAIL;
    /* Never erase the command while the caller is pinning its access. */
    for (;;) {
        xiaotai_critical_enter(&r->lock);
        const bool closed_now = r->phase != WRITING;
        if (closed_now)
            r->phase = CLOSING;
        xiaotai_critical_exit(&r->lock);
        if (closed_now)
            break;
        xiaotai_signal_take(&r->wake, 20);
    }
    emit(r, RTC(ENDED));
    if (!e && r->attempt != RETIRING_DIAL) drain(r, b);
#if XIAOTAI_FEATURE_WECHAT
    if (r->reply) cloud_rtc_release_reply(r->reply);
    if (r->invitation) {
        signal_lock(s);
        Invitation *slots[] = {&s->data->signals.incoming, &s->data->signals.outgoing};
        for (unsigned i = 0; i < 2; ++i)
            if (r->invitation_epoch == online_generation(s) && slots[i]->id == r->invitation)
                cloud_clear_invitation(slots[i]);
        signal_unlock(s);
    }
#endif
    const uint64_t closed_gen = r->generation;
    erase(&r->data->access, sizeof r->data->access);
    cloud_rtc_live_unpublish(r);
    /* Local rollback timeout: keep wake_ctx, video pool and occupancy.
     * SDK timeouts carry nonzero detail and follow normal cleanup. */
    if (e == XIAOTAI_ERR_TIMEOUT && !detail) {
        XIAOTAI_LOGE("rtc", "start callbacks still pinned gen=%llu", (unsigned long long)closed_gen);
        xiaotai_task_exit();
    }
    cloud_rtc_release();
    xiaotai_critical_enter(&r->lock);
    r->done = true; /* final access; session caller reclaims */
    xiaotai_critical_exit(&r->lock);
    const xiaotai_cloud_service_rtc_event closed_ev = {
        .generation = closed_gen, .state = RTC(CLOSED), .result = XIAOTAI_OK,
    };
    (void)xiaotai_event_emit(XIAOTAI_EVENT_CLOUD_SERVICE_RTC, NULL, &closed_ev, sizeof closed_ev);
    xiaotai_task_exit();
}

void cloud_rtc_collect(Session *s)
{
    Run *r = s->rtc;
    if (!r || !run_is_done(r))
        return;
    xiaotai_signal_deinit(&r->pins_drained);
    xiaotai_signal_deinit(&r->control_done);
    xiaotai_signal_deinit(&r->wake);
#if XIAOTAI_FEATURE_ROOM
    cloud_rtc_free_roster(r);
#endif
    xiaotai_mem_free(r->pool);
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO && XIAOTAI_FEATURE_AI_TALK
    if (r->turn) {
        erase(r->turn, sizeof *r->turn);
        xiaotai_mem_free(r->turn);
    }
#endif
    if (r->data) {
        cloud_rtc_clear_notifications(r);
        erase(r->data, sizeof *r->data);
        xiaotai_mem_free(r->data);
    }
    erase(r, sizeof *r);
    xiaotai_mem_free(r);
    s->rtc = NULL;
}

bool cloud_rtc_drain(Session *s)
{
    cloud_rtc_collect(s);
    if (!s->rtc)
        return true;
    Run *r = s->rtc;
    xiaotai_critical_enter(&r->lock);
    if (!r->cancel)
        r->cancel = r->phase == CONNECTED && r->bridge_state == BRIDGE_BOUND ? CANCEL_CONNECTED : CANCEL_OTHER;
    r->bridge_state = BRIDGE_CLOSED;
    xiaotai_critical_exit(&r->lock);
    cloud_rtc_live_notify();
    wake(r);
    return false;
}

static xiaotai_err_t launch(Session *s, Mode mode, uint64_t generation)
{
    if (generation <= highest)
        return XIAOTAI_ERR_INVALID_STATE;
    Run *r = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof *r);
    if (!r)
        return XIAOTAI_ERR_NO_MEM;
    r->data = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r->data);
    if (!r->data) {
        xiaotai_mem_free(r);
        return XIAOTAI_ERR_NO_MEM;
    }
    xiaotai_critical_init(&r->lock);
    r->session = s;
    r->generation = generation;
    r->mode = mode;
#if XIAOTAI_CLOUD_TIRTC && CLOUD_VIDEO
    /* Snapshot under BUSINESS before publishing the run. A later profile
     * must not change the video storage borrowed by this owner. */
    const CloudNoVideo v = s->data->no_video;
    if (s->data->opts.rtc_video_rx_pool != XIAOTAI_CLOUD_SERVICE_RTC_VIDEO_RX_POOL_DISABLED &&
        !(v.stream && v.call && v.voip))
        r->pool_frame_bytes = xiaotai_mem_has_external()
            ? CLOUD_RTC_VIDEO_POOL_FRAME_EXTERNAL
            : CLOUD_RTC_VIDEO_POOL_FRAME_INTERNAL;
#endif
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    if (mode == RTC(LISTEN)) r->live_formats.down = XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS;
#endif
    r->video.need_key = r->down_need_key = true;
    r->control.state = FREE;
    r->bridge_state = BRIDGE_OPEN;
    r->phase = STARTING;
#if XIAOTAI_FEATURE_ROOM
    r->roster_published = 3U;
    r->roster_pinned = 3U;
#endif
    xiaotai_err_t e = xiaotai_signal_init(&r->wake);
    if (!e) {
        e = xiaotai_signal_init(&r->control_done);
        if (e) xiaotai_signal_deinit(&r->wake);
    }
    if (!e) {
        e = xiaotai_signal_init(&r->pins_drained);
        if (e) {
            xiaotai_signal_deinit(&r->control_done);
            xiaotai_signal_deinit(&r->wake);
        }
    }
    if (!e) {
        xiaotai_task_config_t cfg = {.name = "cloud_rtc",
                                     .entry = owner,
                                     .arg = r,
                                     .stack_bytes = 12288,
                                     .stack = XIAOTAI_MEM_BULK,
                                     .priority = 6,
                                     .core = XIAOTAI_CORE_ANY};
        uint64_t previous = highest;
        uint64_t previous_last = s->last_rtc;
        highest = generation;
        s->rtc = r;
        s->last_rtc = generation;
        /* Audio may be held as soon as the live run becomes visible. */
        cloud_rtc_frame_publish(r);
        cloud_rtc_live_publish(r);
        e = xiaotai_task_create(&cfg, &r->task);
        if (e) {
            cloud_rtc_live_unpublish(r);
            cloud_rtc_frame_seal(r);
            s->rtc = NULL;
            s->last_rtc = previous_last;
            xiaotai_signal_deinit(&r->pins_drained);
            xiaotai_signal_deinit(&r->control_done);
            highest = previous;
            xiaotai_signal_deinit(&r->wake);
        }
    }
    if (e) {
        xiaotai_mem_free(r->data);
        xiaotai_mem_free(r);
        return mapped(e);
    }
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_cloud_service_rtc_start(Session *s, Mode mode, uint64_t generation)
{
    if (!generation || (mode != RTC(IDLE) && mode != RTC(DIAL) && mode != RTC(LISTEN)))
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    cloud_rtc_collect(s);
    if (mode == RTC(IDLE)) {
        if (s->last_rtc != generation)
            e = XIAOTAI_ERR_INVALID_STATE;
        else if (!cloud_rtc_drain(s))
            e = XIAOTAI_ERR_BUSY;
    } else if (s->rtc || !cloud_rtc_acquire())
        e = XIAOTAI_ERR_BUSY;
    else {
        e = launch(s, mode, generation);
        if (e)
            cloud_rtc_release();
    }
    return cloud_leave(s, BUSINESS, e);
}

xiaotai_err_t xiaotai_cloud_service_rtc_connect(Session *s, uint64_t generation,
                                                xiaotai_cloud_service_access_ref ref)
{
    if (!generation)
        return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t e = cloud_enter(s, BUSINESS);
    if (e)
        return e;
    Run *r = s->rtc;
    if (!r || r->mode != RTC(DIAL) || generation != r->generation || run_is_cancelled(r))
        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
    int phase = run_phase_get(r);
    if (phase == PENDING || phase == DIALING)
        e = XIAOTAI_ERR_BUSY;
    else if (phase != READY || !s->data->access.token[0] || ref.opaque[0] != s->serial ||
             ref.opaque[1] != s->access_generation ||
             !run_phase_cas(r, READY, WRITING))
        e = XIAOTAI_ERR_INVALID_STATE;
    else {
#if XIAOTAI_FEATURE_WECHAT || XIAOTAI_FEATURE_ROOM
        signal_lock(s);
        bool stale = false;
#if XIAOTAI_FEATURE_WECHAT
        stale = s->voip_access_id && s->voip_access_id != s->data->signals.outgoing.id &&
                s->voip_access_id != s->data->signals.incoming.id;
        if (!stale) {
            s->data->signals.rtc_invitation = s->voip_access_id;
            r->outgoing_voip = s->voip_access_id && s->voip_access_id == s->data->signals.outgoing.id;
        }
#endif
#if XIAOTAI_FEATURE_ROOM
        stale = stale || (!s->device_access && *s->data->access_room &&
                          strcmp(s->data->access_room, s->data->signals.room.id));
#endif
        signal_unlock(s);
        if (stale) {
            invalidate_access(s);
            run_phase_set(r, READY);
            return cloud_leave(s, BUSINESS, XIAOTAI_ERR_INVALID_STATE);
        }
#endif
#if XIAOTAI_FEATURE_ROOM
        if (!s->device_access && *s->data->access_room) {
            r->roster = cloud_rtc_new_roster();
            if (!r->roster) {
                run_phase_set(r, READY);
                return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
            }
            xiaotai_critical_enter(&r->lock);
            r->roster_published = 0U;
            r->roster_pinned = 3U;
            xiaotai_critical_exit(&r->lock);
        }
#endif
#if XIAOTAI_FEATURE_WECHAT
        r->invitation = s->voip_access_id;
        r->invitation_epoch = online_generation(s);
#endif
        strcpy(r->data->room, s->data->access_room);
#if CLOUD_DEVICE_CALL
        r->device = s->device_access;
#endif
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
        /* Access distinguishes a dialled call, an invitation, a room and
         * an assistant. The latter two share stream 1. Never infer a codec
         * from that number or from the packet size. */
        xiaotai_media_audio_pair_t formats = {.up = XIAOTAI_AUDIO_UP_PCMA_8K, .down = XIAOTAI_AUDIO_DOWN_PCMA_8K};
        if (!r->invitation) {
            if (r->device)
                formats.down = XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS;
            else {
                formats.down = XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET;
#if XIAOTAI_FEATURE_AI_TALK
                if (!r->data->room[0]) {
                    r->turn = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof *r->turn);
                    if (!r->turn) {
                        run_phase_set(r, READY);
                        return cloud_leave(s, BUSINESS, XIAOTAI_ERR_NO_MEM);
                    }
                    formats.up = XIAOTAI_AUDIO_UP_OPUS_16K;
                }
#endif
            }
        }
        xiaotai_critical_enter(&r->lock);
        r->live_formats = formats;
        xiaotai_critical_exit(&r->lock);
#endif
        r->data->access = s->data->access;
        invalidate_access(s);
        run_phase_set(r, PENDING);
        wake(r);
    }
    return cloud_leave(s, BUSINESS, e);
}

/* Linux, Beken and the terminal replays embed the frame bridge.
 * The component and its host fixtures build the bridge separately. */
#if XIAOTAI_CLOUD_TIRTC && !defined(XIAOTAI_RTC_SEPARATE_BRIDGE)
#include "cloud_rtc_bridge.c"
#endif
