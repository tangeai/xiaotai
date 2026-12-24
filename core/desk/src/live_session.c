// SPDX-License-Identifier: MIT
/* Owner-serialized session and call arbitration for core/desk live business:
 * - strictly increasing nonzero generations per attempt
 * - incoming RINGING dedup, second incoming auto BUSY_REJECT
 * - independent ring_timeout_ms and answer_timeout_ms deadlines
 * - asynchronous handover via ③ (xiaotai_activity_begin) without polling
 * - atomic TALKING commit ONLY when previous_released && cloud_connected &&
 *   media_ready hold for the same generation before expiry
 * - #144 playback/PA start failure rollback to MEDIA_FAILED with independent
 *   retention of media/cloud/pump cleanup errors
 * - room creation with local-only 4-digit password vs strict 6+4 invite join
 *   that never falls back to creation. */
#include "live_state.h"

#include <stdio.h>
#include <string.h>

#include "xiaotai/ai_wire.h"
#include "xiaotai/json.h"

#define CALL_COMMAND 0x2000U
#define ROOM_COMMAND 0x2200U
#define CALL_SETTLE_MS 300U
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

#define LIVE_TAG "live_session"
#define LIVE_AI_IO_STACK_BYTES 8192U
#define LIVE_AI_IO_PRIORITY 4U

static xiaotai_signal_t s_ai_io_idle_sig;
static atomic_bool s_ai_io_sig_ready;

static void ensure_ai_io_sig(void)
{
    if (!atomic_load(&s_ai_io_sig_ready)) {
        if (xiaotai_signal_init(&s_ai_io_idle_sig) == XIAOTAI_OK) {
            atomic_store(&s_ai_io_sig_ready, true);
        }
    }
}

static void cancel_ai_connect_timer_locked(void)
{
    if (g_live.ai_connect_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai_connect_timer_id);
        g_live.ai_connect_timer_id = 0U;
    }
    g_live.ai_connect_timer_gen = 0U;
}

static void cancel_ai_handshake_timer_locked(void)
{
    if (g_live.ai_handshake_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ai_handshake_timer_id);
        g_live.ai_handshake_timer_id = 0U;
    }
    g_live.ai_handshake_timer_gen = 0U;
}

static void cancel_rtc_drain_timer_locked(void)
{
    if (g_live.drain_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.drain_timer_id);
        g_live.drain_timer_id = 0U;
    }
    g_live.drain_timer_gen = 0U;
}

static void room_log(const char *stage, int err);

static void clear_ai_handoff_locked(void)
{
    g_live.ai_handoff_pending = false;
    g_live.ai_handoff_done_pending = false;
    g_live.ai_handoff_reply_failed = false;
    g_live.ai_handoff_wait_drain = false;
    g_live.ai_handoff_remote_ended = false;
    g_live.ai_handoff_cancel_biz_gen = 0U;
    g_live.ai_handoff_remote_end_rtc_gen = 0U;
    xiaotai_live_wipe(&g_live.ai_handoff, sizeof g_live.ai_handoff);
}

static void clear_ai_handoff_target_locked(void)
{
    g_live.ai_handoff_target_inflight = false;
    g_live.ai_handoff_target_done_pending = false;
    g_live.ai_handoff_target_kind = LIVE_AI_HANDOFF_NONE;
    g_live.ai_handoff_target_biz_gen = 0U;
    g_live.ai_handoff_target_rtc_gen = 0U;
    g_live.ai_handoff_target_online_gen = 0U;
    g_live.ai_handoff_target_err = XIAOTAI_OK;
    g_live.ai_handoff_target_stage = NULL;
    xiaotai_live_wipe(g_live.ai_handoff_target_call_room, sizeof g_live.ai_handoff_target_call_room);
    xiaotai_live_wipe(&g_live.ai_handoff_target_room, sizeof g_live.ai_handoff_target_room);
    xiaotai_live_wipe(&g_live.ai_handoff_target_access_ref, sizeof g_live.ai_handoff_target_access_ref);
}

static void clear_ai_protocol_locked(void)
{
    cancel_ai_connect_timer_locked();
    cancel_ai_handshake_timer_locked();
    g_live.ai_role_id[0] = '\0';
    g_live.ai_request_id[0] = '\0';
    g_live.ai_handshake_sent = false;
    g_live.ai_handshake_acked = false;
    g_live.ai_caption_appending = false;
    g_live.ai_round_started = false;
    g_live.ai_fail_pending = false;
    g_live.ai_fail_biz_gen = 0U;
    g_live.ai_fail_rtc_gen = 0U;
    g_live.ai_fail_stage = NULL;
    g_live.ai_fail_err = XIAOTAI_OK;
    g_live.ai_fail_stop_rtc = false;
}

/* ----------------------------------------------------------- helper calls */

static void cancel_call_timers_locked(void)
{
    if (g_live.ring_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ring_timer_id);
        g_live.ring_timer_id = 0U;
    }
    if (g_live.answer_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.answer_timer_id);
        g_live.answer_timer_id = 0U;
    }
    if (g_live.confirm_timer_id) xiaotai_timer_cancel(g_live.confirm_timer_id);
    g_live.confirm_timer_id = 0;
    g_live.peer_answered = g_live.peer_confirmed = false;
    g_live.subscribing = g_live.subscribed = false;
    g_live.ring_deadline_us = 0;
    g_live.answer_deadline_us = 0;
}

static bool deadline_expired(int64_t deadline_us)
{
    return deadline_us > 0 && xiaotai_time_us() >= deadline_us;
}

static void cancel_room_timer_locked(void)
{
    if (g_live.room_timer_id) xiaotai_timer_cancel(g_live.room_timer_id);
    g_live.room_timer_id = 0;
    g_live.room_deadline_us = 0;
}

void live_session_reset_timers_locked(void)
{
    cancel_call_timers_locked();
    cancel_room_timer_locked();
    cancel_ai_connect_timer_locked();
    cancel_ai_handshake_timer_locked();
    cancel_rtc_drain_timer_locked();
}

xiaotai_err_t xiaotai_live_wait_workers_idle(uint32_t timeout_ms)
{
    ensure_ai_io_sig();
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    for (;;) {
        live_lock_acquire();
        const bool running = g_live.ai_io_running;
        live_lock_release();
        if (!running) return XIAOTAI_OK;
        const int64_t now = xiaotai_time_us();
        if (timeout_ms == 0U || now >= deadline) return XIAOTAI_ERR_BUSY;
        const int64_t rem_ms = (deadline - now + 999LL) / 1000LL;
        const uint32_t step = rem_ms > 50LL ? 50U : (uint32_t)rem_ms;
        if (atomic_load(&s_ai_io_sig_ready)) {
            (void)xiaotai_signal_take(&s_ai_io_idle_sig, step);
        } else {
            xiaotai_delay_ms(step);
        }
    }
}

/* Protected by the live lock. LISTEN can synchronously deliver CONNECTED,
 * which can itself be interrupted by revocation and nested teardown. */
static unsigned s_view_depth;
/* The worker is counted in the drain barrier but never owns a reentrant
 * owner reset. Only the outermost owner frame may perform that reset. */
static unsigned s_wire_depth;
static bool s_deferred_reset;
static void drain_view_for_reset(void);
static void drain_pending_cloud_for_reset(void);
static void begin_view_teardown_owner(void);
static void complete_view_drain_owner(uint64_t rtc_gen, xiaotai_err_t drain_err);
static void continue_answer_after_view_owner(uint64_t gen, xiaotai_err_t drain_err);
static void flush_pending_view_io_owner(void);
static void flush_pending_ai_handoff_owner(void);
static void flush_pending_ai_handoff_target_owner(void);
static void execute_ai_handoff_target_owner(const live_ai_handoff_t *handoff);
static void live_session_dispatch_request_impl(const xiaotai_ui_request_t *req, bool external);

void xiaotai_live_reset(void)
{
    live_lock_ensure();
    live_lock_acquire();
    g_live.ai_io_stopping = true; /* seal admission before dropping the lock */
    if (xiaotai_on_owner() && s_view_depth > s_wire_depth) {
        /* A synchronous device callback cannot wait for its own return. */
        s_deferred_reset = true;
        live_lock_release();
        return;
    }
    live_lock_release();
    live_session_prepare_reset();
    live_lock_acquire();
    live_session_reset_timers_locked();
    xiaotai_live_wipe(&g_live, sizeof g_live);
    live_lock_release();
    live_diag_reset();
}

static void leave_view_locked(void)
{
    if (--s_view_depth == s_wire_depth && s_deferred_reset && xiaotai_on_owner()) {
        s_deferred_reset = false;
        live_lock_release();
        xiaotai_live_reset();
        live_lock_acquire();
    }
}

static bool enter_operation(void)
{
    live_lock_acquire();
    const bool admitted = g_live.registered && !g_live.ai_io_stopping;
    if (admitted) ++s_view_depth;
    live_lock_release();
    return admitted;
}

static void leave_operation(void)
{
    live_lock_acquire();
    leave_view_locked();
    live_lock_release();
}

void live_session_prepare_reset(void)
{
    live_lock_acquire();
    cancel_ai_connect_timer_locked();
    cancel_ai_handshake_timer_locked();
    cancel_rtc_drain_timer_locked();
    g_live.ai_fail_pending = false;
    clear_ai_handoff_locked();
    clear_ai_handoff_target_locked();
    g_live.ai_cancel_drain_rtc_gen = 0U;
    g_live.view_preempt_pending = false;
    g_live.view_answer_handover_gen = 0U;
    for (size_t i = 0U; i < g_live.ai_io_count; ++i) {
        const size_t idx = (g_live.ai_io_head + i) % LIVE_AI_IO_CAP;
        if (g_live.ai_io_queue[idx].kind == LIVE_VIEW_SUBSCRIBE) {
            g_live.view_subscribing = false;
        } else if (g_live.ai_io_queue[idx].kind == LIVE_VIEW_UNSUBSCRIBE) {
            g_live.view_unsubscribing = false;
        }
    }
    for (size_t i = 0U; i < LIVE_AI_IO_CAP; ++i) {
        xiaotai_live_wipe(&g_live.ai_io_queue[i], sizeof g_live.ai_io_queue[i]);
    }
    g_live.ai_io_head = 0U;
    g_live.ai_io_count = 0U;
    live_lock_release();
    drain_view_for_reset();
    /* Never wipe g_live or drain cloud while an in-flight async worker holds
     * BUSINESS or references g_live/cloud_session. */
    while (xiaotai_live_wait_workers_idle(200U) != XIAOTAI_OK) {
    }
    drain_pending_cloud_for_reset();
}

#define LIVE_AUDIO_STREAM_AI        1U
#define LIVE_AUDIO_STREAM_ROOM      1U
#define LIVE_AUDIO_STREAM_CALL      10U
#define LIVE_AUDIO_STREAM_VIEW_DOWN 14U
#define LIVE_VIDEO_STREAM_NONE      0U
#define LIVE_VIDEO_STREAM_CAMERA    11U

typedef xiaotai_video_mode_t (*video_query_t)(void);

static xiaotai_video_mode_t preferred_video(video_query_t query)
{
    const xiaotai_video_mode_t mode = query ? query() : XIAOTAI_VIDEO_OFF;
    return mode == XIAOTAI_VIDEO_H264 || mode == XIAOTAI_VIDEO_MJPEG ? mode : XIAOTAI_VIDEO_OFF;
}

static xiaotai_err_t stop_pump_if_running(uint64_t generation)
{
    xiaotai_err_t (*installed_stop)(uint64_t) = NULL;
    xiaotai_live_pump_stop_fn legacy_stop = NULL;
    void *ctx = NULL;
    bool should_stop = false;

    live_lock_acquire();
    if (g_live.pump_running && g_live.pump_gen == generation) {
        g_live.pump_running = false;
        g_live.pump_gen = 0U;
        installed_stop = g_live.pump_ops.stop;
        legacy_stop = g_live.assembly.pump_stop;
        ctx = g_live.assembly.pump_ctx;
        should_stop = true;
    }
    live_lock_release();

    if (!should_stop) return XIAOTAI_OK;
    live_diag_count_pump_stop();
    if (installed_stop) return installed_stop(generation);
    return legacy_stop ? legacy_stop(generation, ctx) : XIAOTAI_OK;
}

/* Only the serialized owner starts a view. A nested teardown transfers
 * cleanup back to that owner because media_stop rejects STARTING. */
static uint64_t s_view_starting;

static xiaotai_err_t start_pump_for_gen(uint64_t generation, uint8_t audio_stream, uint8_t video_stream)
{
    xiaotai_err_t (*installed_start)(uint64_t, uint8_t, uint8_t) = NULL;
    xiaotai_live_pump_start_fn legacy_start = NULL;
    void *ctx = NULL;
    live_lock_acquire();
    const bool required = s_view_starting == generation;
    installed_start = g_live.pump_ops.start;
    legacy_start = g_live.assembly.pump_start;
    ctx = g_live.assembly.pump_ctx;
    live_lock_release();

    if (!installed_start && !legacy_start) return required ? XIAOTAI_ERR_INVALID_STATE : XIAOTAI_OK;
    const xiaotai_err_t err = installed_start ? installed_start(generation, audio_stream, video_stream)
                                              : legacy_start(generation, video_stream != LIVE_VIDEO_STREAM_NONE, ctx);
    if (err == XIAOTAI_OK) {
        live_lock_acquire();
        g_live.pump_running = true;
        g_live.pump_gen = generation;
        live_lock_release();
        live_diag_count_pump_start();
    }
    return err;
}

static xiaotai_err_t stop_cloud_rtc(uint64_t generation)
{
    xiaotai_cloud_service_session *s = NULL;
    xiaotai_err_t (*rtc_start)(xiaotai_cloud_service_session *, xiaotai_cloud_service_rtc_mode, uint64_t) = NULL;
    live_lock_acquire();
    if (g_live.has_cloud_ops && g_live.cloud_session && g_live.cloud_ops.rtc_start) {
        s = g_live.cloud_session;
        rtc_start = g_live.cloud_ops.rtc_start;
    }
    live_lock_release();
    if (!rtc_start || generation == 0U) return XIAOTAI_OK;
    return rtc_start(s, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, generation);
}

static void flush_pending_ai_fail_owner(void);
static void on_rtc_drain_retry_timeout(void *ctx);

/* Outgoing attempts outlive MQTT presence. Keep the exact service binding
 * until cancellation completes, independent of the current online generation. */
typedef struct {
    xiaotai_cloud_service_session *session;
    xiaotai_err_t (*cancel)(xiaotai_cloud_service_session *, uint64_t);
    uint64_t attempt;
} voip_attempt_t;

static voip_attempt_t s_outgoing, s_cancel_pending;

/* Owner calls hold s_view_depth. Reset calls only after the owner and wire
 * worker have drained. No new outgoing attempt can replace a pending one. */
static xiaotai_err_t flush_voip_cancel(void)
{
    live_lock_acquire();
    const voip_attempt_t op = s_cancel_pending;
    if (op.attempt) ++s_view_depth;
    live_lock_release();
    if (!op.attempt) return XIAOTAI_OK;
    const xiaotai_err_t err = op.cancel(op.session, op.attempt);
    live_lock_acquire();
    if (err != XIAOTAI_ERR_BUSY && s_cancel_pending.attempt == op.attempt)
        s_cancel_pending = (voip_attempt_t){0};
    leave_view_locked();
    live_lock_release();
    return err;
}

/* Mirror the two invitation slots in the cloud service. A BUSY rejection
 * retains its source binding even if MQTT or the live binding disappears. */
typedef struct {
    xiaotai_cloud_service_session *session;
    xiaotai_err_t (*reject)(xiaotai_cloud_service_session *, xiaotai_cloud_service_voip_ref, uint8_t);
    xiaotai_cloud_service_voip_ref ref;
    uint8_t reason;
} voip_rejection_t;

static voip_rejection_t s_incoming, s_reject_pending[2];

static bool has_rejection_locked(void)
{
    return s_reject_pending[0].session || s_reject_pending[1].session;
}

static bool flush_voip_rejections(void)
{
    bool busy = false;
    for (unsigned i = 0; i < 2; ++i) {
        live_lock_acquire();
        const voip_rejection_t op = s_reject_pending[i];
        if (op.session) ++s_view_depth;
        live_lock_release();
        if (!op.session) continue;
        const xiaotai_err_t err = op.reject(op.session, op.ref, op.reason);
        live_lock_acquire();
        if (err == XIAOTAI_ERR_BUSY) busy = true;
        else s_reject_pending[i] = (voip_rejection_t){0};
        leave_view_locked();
        live_lock_release();
    }
    return busy;
}

static bool has_pending_room_drain_locked(void)
{
    return g_live.room_drain_left || g_live.room_drain_leave;
}

static bool has_pending_view_io_locked(void)
{
    return g_live.view_sub_done_pending || g_live.view_unsub_done_pending ||
           g_live.view_subscribing || g_live.view_unsubscribing;
}

static bool has_pending_drain_locked(void)
{
    return g_live.draining_rtc_gen != 0U || has_pending_room_drain_locked() ||
           has_pending_view_io_locked() ||
           g_live.ai_handoff_pending || g_live.ai_handoff_done_pending ||
           g_live.ai_handoff_target_inflight || g_live.ai_handoff_target_done_pending ||
           s_cancel_pending.attempt || has_rejection_locked();
}

static void cancel_rtc_drain_timer_if_idle_locked(void)
{
    if (!has_pending_drain_locked()) {
        cancel_rtc_drain_timer_locked();
    }
}

/* Flush pending room LEFT/leave cleanup that previously hit BUSINESS contention.
 * Caller must hold s_view_depth (owner) or be inside reset after views & workers
 * have exited. Zero heap allocation. */
static xiaotai_err_t flush_pending_room_drain(void)
{
    bool do_left = false;
    bool do_leave = false;
    xiaotai_cloud_service_link link = {0};
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;

    live_lock_acquire();
    do_left = g_live.room_drain_left;
    do_leave = g_live.room_drain_leave;
    if (do_left || do_leave) {
        link = g_live.room_drain_link;
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        has_cloud = g_live.has_cloud_ops && cs != NULL;
    }
    live_lock_release();

    if (!do_left && !do_leave) return XIAOTAI_OK;
    if (!has_cloud) {
        live_lock_acquire();
        g_live.room_drain_left = false;
        g_live.room_drain_leave = false;
        xiaotai_live_wipe(&g_live.room_drain_link, sizeof g_live.room_drain_link);
        if (xiaotai_on_owner()) cancel_rtc_drain_timer_if_idle_locked();
        live_lock_release();
        return XIAOTAI_OK;
    }

    xiaotai_err_t left_err = XIAOTAI_OK;
    xiaotai_err_t leave_err = XIAOTAI_OK;
    if (do_left && cops.room_presence) {
        left_err = cops.room_presence(cs, &link, XIAOTAI_CLOUD_SERVICE_LEFT);
    }
    if (do_leave && cops.room_leave) {
        leave_err = cops.room_leave(cs, &link.room);
    }

    bool still_busy = false;
    live_lock_acquire();
    const bool same_link = strcmp(g_live.room_drain_link.room.id, link.room.id) == 0 &&
                           strcmp(g_live.room_drain_link.session_id, link.session_id) == 0;
    if (same_link) {
        if (do_left && left_err != XIAOTAI_ERR_BUSY) g_live.room_drain_left = false;
        if (do_leave && leave_err != XIAOTAI_ERR_BUSY) g_live.room_drain_leave = false;
        if (!g_live.room_drain_left && !g_live.room_drain_leave) {
            xiaotai_live_wipe(&g_live.room_drain_link, sizeof g_live.room_drain_link);
            if (xiaotai_on_owner()) cancel_rtc_drain_timer_if_idle_locked();
        } else {
            still_busy = (do_left && left_err == XIAOTAI_ERR_BUSY) ||
                         (do_leave && leave_err == XIAOTAI_ERR_BUSY);
        }
    }
    live_lock_release();

    return still_busy ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
}

/* Independent owner-serialized cloud drain retry timer (zero heap, no 2s cap).
 * Ensures pending room LEFT/leave and old RTC IDLE that hit BUSINESS contention
 * drain automatically once BUSINESS is released, even with no AI worker alive. */
static void arm_drain_retry_owner(void)
{
    if (!xiaotai_framework_active() || !xiaotai_on_owner()) return;

    uint64_t seq = 0U;
    live_lock_acquire();
    const bool need_arm = !g_live.ai_io_stopping &&
                          has_pending_drain_locked() &&
                          g_live.drain_timer_id == 0U;
    if (need_arm) {
        seq = ++g_live.drain_timer_seq;
        if (seq == 0U) seq = ++g_live.drain_timer_seq;
    }
    live_lock_release();
    if (!need_arm) return;

    uint32_t tid = 0U;
    const xiaotai_err_t terr = xiaotai_timer_start(
        LIVE_RTC_DRAIN_RETRY_MS, on_rtc_drain_retry_timeout, (void *)(uintptr_t)(uint32_t)seq, &tid);
    if (terr != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "rtc drain retry timer start failed: err=%d", (int)terr);
        return;
    }

    bool kept = false;
    live_lock_acquire();
    if (!g_live.ai_io_stopping && has_pending_drain_locked() && g_live.drain_timer_id == 0U) {
        g_live.drain_timer_id = tid;
        g_live.drain_timer_gen = seq;
        kept = true;
    }
    live_lock_release();
    if (!kept) {
        xiaotai_timer_cancel(tid);
    }
}

static void arm_rtc_drain_retry_owner(uint64_t rtc_gen)
{
    (void)rtc_gen;
    arm_drain_retry_owner();
}

static void owner_arm_rtc_drain_job(void *ctx)
{
    (void)ctx;
    arm_drain_retry_owner();
}

static void request_drain_retry(void)
{
    if (!xiaotai_framework_active()) return;
    if (xiaotai_on_owner()) {
        arm_drain_retry_owner();
        return;
    }
    const int64_t deadline = xiaotai_time_us() + 500000LL;
    for (;;) {
        if (xiaotai_run(owner_arm_rtc_drain_job, NULL) == XIAOTAI_OK) return;
        live_lock_acquire();
        const bool still_needed = !g_live.ai_io_stopping &&
                                  has_pending_drain_locked() &&
                                  g_live.drain_timer_id == 0U;
        live_lock_release();
        if (!still_needed || !xiaotai_framework_active() || xiaotai_time_us() >= deadline) return;
        xiaotai_delay_ms(5U);
    }
}

static void request_rtc_drain_retry(uint64_t rtc_gen)
{
    if (rtc_gen == 0U) return;
    request_drain_retry();
}

static void reject_voip_owner(voip_rejection_t op)
{
    if (!op.session || !op.reject) return;
    live_lock_acquire();
    /* The cloud retains both references until rejection or peer expiry. */
    s_reject_pending[s_reject_pending[0].session ? 1 : 0] = op;
    live_lock_release();
    if (flush_voip_rejections()) arm_drain_retry_owner();
}

static void run_pending_drain_owner(void)
{
    uint64_t drain_gen = 0U;
    bool has_room = false, has_cancel = false, has_reject = false, has_view_io = false, has_ai_handoff = false;

    live_lock_acquire();
    /* Never clear draining_rtc_gen merely because a newer fg_rtc_gen/call_rtc_gen
     * was allocated before actually taking over the RTC slot; only clear once
     * RTC_IDLE succeeds/reports INVALID_STATE, RTC_CLOSED arrives, or a newer
     * rtc_start(DIAL/LISTEN) succeeds via clear_older_draining_locked(). */
    if (!g_live.ai_io_stopping && has_pending_drain_locked()) {
        drain_gen = g_live.draining_rtc_gen;
        has_room = has_pending_room_drain_locked();
        has_cancel = s_cancel_pending.attempt != 0;
        has_reject = has_rejection_locked();
        has_view_io = has_pending_view_io_locked();
        has_ai_handoff = g_live.ai_handoff_pending || g_live.ai_handoff_done_pending ||
                         g_live.ai_handoff_target_inflight || g_live.ai_handoff_target_done_pending;
        if (drain_gen || has_room || has_cancel || has_reject || has_view_io) {
            ++s_view_depth;
        }
    }
    live_lock_release();

    if (!drain_gen && !has_room && !has_cancel && !has_reject && !has_view_io) {
        if (has_ai_handoff) {
            arm_drain_retry_owner();
        }
        return;
    }
    if (has_reject) (void)flush_voip_rejections();
    if (has_cancel) (void)flush_voip_cancel();

    if (has_room) {
        (void)flush_pending_room_drain();
    }

    xiaotai_err_t rtc_err = XIAOTAI_OK;
    if (drain_gen != 0U) {
        rtc_err = stop_cloud_rtc(drain_gen);
    }
    bool complete_handover = false;
    bool finish_view = false;
    bool run_ai_handoff = false;
    live_ai_handoff_t ai_handoff = {0};
    uint64_t hgen = 0U;
    bool reschedule = false;

    live_lock_acquire();
    if (drain_gen != 0U && g_live.draining_rtc_gen == drain_gen) {
        if (rtc_err == XIAOTAI_OK) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai_cancel_drain_rtc_gen == drain_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            if (g_live.view_waiting_drain && g_live.fg_rtc_gen == drain_gen) {
                finish_view = true;
            } else if (!g_live.ai_io_stopping &&
                       g_live.handover_pending &&
                       !g_live.handover_defer &&
                       g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
                       g_live.handover_gen == g_live.snap.call.generation) {
                /* Incoming answer preemption always takes priority over any stale AI handoff. */
                clear_ai_handoff_locked();
                complete_handover = true;
                hgen = g_live.handover_gen;
            } else if (!g_live.ai_io_stopping && g_live.ai_handoff_wait_drain &&
                       g_live.ai_handoff.rtc_gen == drain_gen) {
                if (g_live.handover_pending || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE ||
                    !g_live.cloud_online || g_live.online_gen != g_live.ai_handoff.online_gen) {
                    clear_ai_handoff_locked();
                } else {
                    ai_handoff = g_live.ai_handoff;
                    run_ai_handoff = true;
                    clear_ai_handoff_locked();
                }
            }
        } else if (rtc_err != XIAOTAI_ERR_BUSY) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai_cancel_drain_rtc_gen == drain_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            if (g_live.view_waiting_drain && g_live.fg_rtc_gen == drain_gen) {
                finish_view = true;
            } else if (g_live.handover_pending) {
                clear_ai_handoff_locked();
                if (rtc_err != XIAOTAI_ERR_INVALID_STATE) {
                    g_live.handover_drain_err = rtc_err;
                }
            } else if (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == drain_gen) {
                if (!g_live.ai_io_stopping && rtc_err == XIAOTAI_ERR_INVALID_STATE &&
                    g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
                    g_live.cloud_online && g_live.online_gen == g_live.ai_handoff.online_gen) {
                    ai_handoff = g_live.ai_handoff;
                    run_ai_handoff = true;
                }
                clear_ai_handoff_locked();
            }
        }
    }
    cancel_rtc_drain_timer_if_idle_locked();
    reschedule = !g_live.ai_io_stopping && has_pending_drain_locked();
    live_lock_release();

    if (finish_view) {
        complete_view_drain_owner(drain_gen, rtc_err);
    }
    /* Execute AI handoff target while STILL holding s_view_depth so concurrent
     * xiaotai_live_reset() cannot tear down cs before async handoff starts! */
    if (run_ai_handoff) {
        execute_ai_handoff_target_owner(&ai_handoff);
        xiaotai_live_wipe(&ai_handoff, sizeof ai_handoff);
    }
    live_lock_acquire();
    leave_view_locked();
    live_lock_release();

    if (complete_handover && hgen != 0U) {
        live_session_on_handover_complete(hgen, XIAOTAI_OK);
    }
    if (reschedule) {
        arm_drain_retry_owner();
    }
}

static void owner_run_drain_job(void *ctx)
{
    (void)ctx;
    flush_pending_ai_handoff_owner();
    flush_pending_ai_handoff_target_owner();
    run_pending_drain_owner();
}

static void on_rtc_drain_retry_timeout(void *ctx)
{
    flush_pending_ai_fail_owner();
    flush_pending_ai_handoff_owner();
    flush_pending_ai_handoff_target_owner();
    flush_pending_view_io_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    bool matched = false;

    live_lock_acquire();
    if (g_live.drain_timer_id != 0U && (uint32_t)g_live.drain_timer_gen == expected_lo) {
        g_live.drain_timer_id = 0U;
        g_live.drain_timer_gen = 0U;
        matched = !g_live.ai_io_stopping && has_pending_drain_locked();
    }
    live_lock_release();

    if (matched) {
        run_pending_drain_owner();
    }
}

/* Re-verify a previously BUSY draining RTC generation per cloud_service.h:354-360
 * so a single dropped RTC_CLOSED event never permanently wedges future answers.
 * Clears draining_rtc_gen ONLY when IDLE returns XIAOTAI_OK (truly drained);
 * keeps draining_rtc_gen intact when still XIAOTAI_ERR_BUSY. */
static xiaotai_err_t recheck_draining_rtc_owner(void)
{
    uint64_t drain_gen = 0U;
    live_lock_acquire();
    drain_gen = g_live.draining_rtc_gen;
    live_lock_release();
    if (drain_gen == 0U) return XIAOTAI_OK;

    const xiaotai_err_t err = stop_cloud_rtc(drain_gen);
    if (err == XIAOTAI_OK) {
        bool finish_view = false;
        live_lock_acquire();
        if (g_live.draining_rtc_gen == drain_gen) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == drain_gen) {
                clear_ai_handoff_locked();
            }
            if (xiaotai_on_owner()) cancel_rtc_drain_timer_if_idle_locked();
            finish_view = g_live.view_waiting_drain && g_live.fg_rtc_gen == drain_gen;
        }
        live_lock_release();
        if (finish_view && xiaotai_on_owner()) {
            complete_view_drain_owner(drain_gen, XIAOTAI_OK);
        }
    } else if (err == XIAOTAI_ERR_BUSY) {
        arm_drain_retry_owner();
    } else {
        bool finish_view = false;
        live_lock_acquire();
        if (g_live.draining_rtc_gen == drain_gen) {
            if (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == drain_gen) {
                clear_ai_handoff_locked();
            }
            if (g_live.view_waiting_drain && g_live.fg_rtc_gen == drain_gen) {
                g_live.draining_rtc_gen = 0U;
                if (xiaotai_on_owner()) cancel_rtc_drain_timer_if_idle_locked();
                finish_view = true;
            }
        }
        live_lock_release();
        if (finish_view && xiaotai_on_owner()) {
            complete_view_drain_owner(drain_gen, err);
        }
    }
    return err;
}

static void clear_older_draining_locked(uint64_t started_rtc_gen)
{
    if (g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen < started_rtc_gen) {
        g_live.draining_rtc_gen = 0U;
        if (xiaotai_on_owner()) {
            cancel_rtc_drain_timer_if_idle_locked();
        }
    }
}

static xiaotai_media_status_t stop_media_for_gen(uint64_t generation)
{
    bool started = false;
    xiaotai_media_status_t (*stop)(uint64_t, uint32_t) = NULL;
    live_lock_acquire();
    if (g_live.media_started && g_live.media_gen == generation) {
        g_live.media_started = false;
        g_live.media_gen = 0U;
        started = true;
    }
    stop = live_media_ops()->stop;
    live_lock_release();
    if (!started || !stop || generation == 0U) return XIAOTAI_MEDIA_OK;
    return stop(generation, 0U);
}

static void end_fg_activity_locked(void)
{
    if (g_live.fg_activity_id != 0U) {
        const uint32_t id = g_live.fg_activity_id;
        g_live.fg_activity_id = 0U;
        live_lock_release();
        xiaotai_activity_end(id);
        live_lock_acquire();
    }
}

static void end_call_activity_locked(void)
{
    if (g_live.call_activity_id != 0U) {
        const uint32_t id = g_live.call_activity_id;
        g_live.call_activity_id = 0U;
        live_lock_release();
        xiaotai_activity_end(id);
        live_lock_acquire();
    }
}

static void clear_room_private_locked(void)
{
    cancel_room_timer_locked();
    g_live.join_sent = g_live.leaving = g_live.mic_pending = false;
    g_live.mic_request = 1;
    g_live.room_created_locally = false;
    xiaotai_live_wipe(g_live.room_local_password, sizeof g_live.room_local_password);
    memset(&g_live.active_room, 0, sizeof g_live.active_room);
    memset(g_live.room_session_id, 0, sizeof g_live.room_session_id);
    g_live.snap.room_code[0] = '\0';
    g_live.snap.talker[0] = '\0';
    g_live.member_count = 0;
    g_live.snap.room_members = 0U;
    g_live.snap.room_up = 0U;
    g_live.snap.room_down = 0U;
    g_live.snap.room_signal = 0U;
    g_live.snap.ptt = 0U;
}

typedef struct {
    xiaotai_media_status_t media;
    xiaotai_err_t cloud;
    xiaotai_err_t pump;
} fg_cleanup_t;

static fg_cleanup_t teardown_fg_activity_owner(void)
{
    fg_cleanup_t cleanup = {0};
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool rtc_started = false;
    bool was_room = false;
    xiaotai_cloud_service_room room_copy = {0};
    xiaotai_cloud_service_link link_copy = {0};

    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;

    live_lock_acquire();
    if (g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_closing || g_live.view_waiting_drain) {
        live_lock_release();
        begin_view_teardown_owner();
        return cleanup;
    }
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    rtc_gen = g_live.fg_rtc_gen;
    rtc_started = g_live.fg_rtc_started;
    const bool guarded = g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE;
    if (guarded) ++s_view_depth;
    g_live.fg_rtc_gen = 0U;
    g_live.fg_rtc_started = false;
    if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE) {
        biz_gen = g_live.snap.ai.generation;
        if (rtc_gen != 0U && rtc_started && g_live.ai_io_running) {
            g_live.ai_cancel_drain_rtc_gen = rtc_gen;
        }
        g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        g_live.snap.ai.elapsed_s = 0U;
        g_live.ai_start_us = 0;
        g_live.fg_has_access = false;
        clear_ai_protocol_locked();
        clear_ai_handoff_locked();
    } else if (g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE) {
        biz_gen = g_live.snap.room.generation;
        was_room = true;
        room_copy = g_live.active_room;
        link_copy.room = g_live.active_room;
        memcpy(link_copy.session_id, g_live.room_session_id, sizeof link_copy.session_id);
        g_live.snap.room.state = XIAOTAI_UI_SESSION_IDLE;
        g_live.snap.room.elapsed_s = 0U;
        g_live.room_start_us = 0;
        g_live.fg_has_access = false;
        clear_room_private_locked();
    }
    if (biz_gen != 0U) live_publish_locked();
    live_lock_release();

    if (rtc_gen != 0U) {
        cleanup.pump = stop_pump_if_running(rtc_gen);
        cleanup.media = stop_media_for_gen(rtc_gen);
    }
    xiaotai_err_t left_err = XIAOTAI_OK;
    xiaotai_err_t leave_err = XIAOTAI_OK;
    if (was_room && has_cloud && room_copy.id[0] != '\0') {
        if (cops.room_presence && link_copy.session_id[0] != '\0')
            left_err = cops.room_presence(cs, &link_copy, XIAOTAI_CLOUD_SERVICE_LEFT);
        if (cops.room_leave)
            leave_err = cops.room_leave(cs, &room_copy);
    }
    const bool need_left = was_room && has_cloud && left_err == XIAOTAI_ERR_BUSY;
    const bool need_leave = was_room && has_cloud && leave_err == XIAOTAI_ERR_BUSY;
    if (need_left || need_leave) {
        live_lock_acquire();
        g_live.room_drain_left = need_left;
        g_live.room_drain_leave = need_leave;
        g_live.room_drain_link = link_copy;
        live_lock_release();
    }
    bool arm_retry = need_left || need_leave;
    if (rtc_gen != 0U && rtc_started) {
        const xiaotai_err_t rtc_err = has_cloud && cops.rtc_start
            ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen) : XIAOTAI_OK;
        cleanup.cloud = rtc_err;
        live_lock_acquire();
        if (rtc_err == XIAOTAI_ERR_BUSY) {
            g_live.draining_rtc_gen = rtc_gen;
            g_live.handover_drain_err = XIAOTAI_OK;
            arm_retry = true;
        } else if (rtc_err != XIAOTAI_OK) {
            if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
                cancel_rtc_drain_timer_if_idle_locked();
            }
            if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            if (g_live.handover_pending) g_live.handover_drain_err = rtc_err;
        } else {
            if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
                cancel_rtc_drain_timer_if_idle_locked();
            }
            if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
        }
        live_lock_release();
    }
    if (arm_retry) {
        arm_drain_retry_owner();
    }
    if (guarded) {
        live_lock_acquire();
        leave_view_locked();
        live_lock_release();
    }
    return cleanup;
}

/* No caller-owned pointer is queued. Only the owner can return the lease.
 * If the framework has stopped, it already discarded the lease. */
static void finish_call_owner(uint64_t gen, xiaotai_ui_call_reason_t reason, bool teardown_resources);

static bool foreground_open_locked(void)
{
    return g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
           g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
           g_live.view_closing || g_live.view_waiting_drain ||
           g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE;
}

static bool session_open_locked(void)
{
    return foreground_open_locked() || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE;
}

static void close_view_for_reset(void *ctx)
{
    (void)ctx;
    live_lock_acquire();
    /* An AI dial awaiting READY owns the backend needed to reject a ringing call. */
    const bool close_view = g_live.ai_io_stopping &&
        (g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_closing || g_live.view_waiting_drain);
    const bool close_other = g_live.ai_io_stopping && !close_view && foreground_open_locked();
    const uint64_t call = g_live.ai_io_stopping && g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE
                              ? g_live.snap.call.generation : 0;
    ++s_view_depth;
    if (close_other) end_fg_activity_locked();
    live_lock_release();
    if (close_view) begin_view_teardown_owner();
    if (close_other) teardown_fg_activity_owner();
    if (call) finish_call_owner(call, XIAOTAI_UI_LOCAL_HANGUP, true);
    live_lock_acquire();
    leave_view_locked();
    live_lock_release();
}

static void drain_view_for_reset(void)
{
    bool queued = false;
    for (;;) {
        live_lock_acquire();
        const bool busy = s_view_depth != 0U;
        const bool open = session_open_locked();
        live_lock_release();
        if (!busy && !open) break;
        if (!busy && (xiaotai_on_owner() || !xiaotai_framework_active())) {
            close_view_for_reset(NULL);
        } else if (!busy && !queued && xiaotai_run(close_view_for_reset, NULL) == XIAOTAI_OK) {
            queued = true;
        } else {
            xiaotai_delay_ms(1U);
        }
    }
}

static void drain_pending_cloud_for_reset(void)
{
    /* Reset disabled the retry timer and waited for owner callbacks and
     * workers to exit. Complete any outstanding room cleanup (LEFT/leave)
     * and RTC drain before the session handle disappears. */
    for (;;) {
        const bool reject_busy = flush_voip_rejections();
        const xiaotai_err_t cancel_err = flush_voip_cancel();
        const xiaotai_err_t room_err = flush_pending_room_drain();
        const xiaotai_err_t rtc_err = recheck_draining_rtc_owner();
        if (!reject_busy && cancel_err != XIAOTAI_ERR_BUSY && room_err != XIAOTAI_ERR_BUSY &&
            rtc_err != XIAOTAI_ERR_BUSY) break;
        xiaotai_delay_ms(5U);
    }
}

static void on_fg_activity_revoked(uint32_t id, xiaotai_revoke_t reason, void *ctx)
{
    (void)reason;
    (void)ctx;
    bool is_view = false;
    live_lock_acquire();
    if (g_live.fg_activity_id == id) g_live.fg_activity_id = 0U;
    is_view = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_closing || g_live.view_waiting_drain;
    live_lock_release();
    if (is_view) begin_view_teardown_owner();
    else teardown_fg_activity_owner();
}

static void on_call_activity_revoked(uint32_t id, xiaotai_revoke_t reason, void *ctx)
{
    (void)reason;
    (void)ctx;
    live_lock_acquire();
    const bool match = id && g_live.call_activity_id == id;
    const uint64_t gen = g_live.snap.call.generation;
    if (match) {
        ++s_view_depth;
        g_live.call_activity_id = 0; /* already released by arbitration */
    }
    live_lock_release();
    if (match) {
        finish_call_owner(gen, XIAOTAI_UI_LOCAL_HANGUP, true);
        leave_operation();
    }
}

/* -------------------------------------------------------- call lifecycle */

static void resolve_peer_name_locked(const char *peer_id, char out[65])
{
    if (!peer_id || !peer_id[0]) {
        out[0] = '\0';
        return;
    }
    for (uint16_t i = 0U; i < g_live.snap.device_count; ++i) {
        if (strcmp(g_live.devices[i].id, peer_id) == 0 && g_live.devices[i].name[0] != '\0') {
            live_copy_utf8(out, 65U, g_live.devices[i].name);
            return;
        }
    }
    live_copy_utf8(out, 65U, peer_id);
}

static void finish_call_owner(uint64_t gen, xiaotai_ui_call_reason_t reason, bool teardown_resources)
{
    bool active_match = false;
    bool cancel = false;
    voip_rejection_t decline = {0};
    uint64_t rtc_gen = 0U;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen && g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        active_match = true;
        if (g_live.wechat) {
            const bool local = reason != XIAOTAI_UI_PEER_CANCEL && reason != XIAOTAI_UI_PEER_REJECT &&
                               reason != XIAOTAI_UI_PEER_HANGUP;
            cancel = local && s_outgoing.attempt == gen;
            if (local && g_live.snap.call.incoming) decline = s_incoming;
        }
        s_incoming = (voip_rejection_t){0};
        if (cancel) s_cancel_pending = s_outgoing;
        s_outgoing = (voip_attempt_t){0};
        g_live.call_online = 0;
        g_live.wechat = g_live.confirmed = false;
        g_live.voip_ref = (xiaotai_cloud_service_voip_ref){0};
        g_live.call_down = 0;
        ++s_view_depth;
        rtc_gen = g_live.call_rtc_gen;
        g_live.call_rtc_gen = 0U;
        cancel_call_timers_locked();
        g_live.snap.call.state = XIAOTAI_UI_CALL_IDLE;
        g_live.snap.call.ringing = 0U;
        g_live.snap.call.end_reason = (uint8_t)reason;
        g_live.call_has_access = false;
        g_live.handover_pending = false;
        g_live.handover_gen = 0U;
        g_live.handover_drain_err = XIAOTAI_OK;
        if (g_live.view_answer_handover_gen == gen) g_live.view_answer_handover_gen = 0U;
        g_live.call_talk_start_us = 0;
        end_call_activity_locked();
        live_publish_locked();
    }
    live_lock_release();

    if (cancel && flush_voip_cancel() == XIAOTAI_ERR_BUSY) arm_drain_retry_owner();
    if (decline.session) reject_voip_owner(decline);
    if (active_match && teardown_resources) {
        if (rtc_gen != 0U) {
            (void)stop_pump_if_running(rtc_gen);
            (void)stop_media_for_gen(rtc_gen);
            if (stop_cloud_rtc(rtc_gen) == XIAOTAI_ERR_BUSY) {
                live_lock_acquire();
                g_live.draining_rtc_gen = rtc_gen;
                live_lock_release();
                arm_rtc_drain_retry_owner(rtc_gen);
            }
        } else {
            /* Answering timed out/aborted before starting a new call RTC:
             * opportunistically re-verify any previously BUSY draining RTC. */
            (void)recheck_draining_rtc_owner();
        }
    }
    if (active_match) {
        live_lock_acquire();
        leave_view_locked();
        live_lock_release();
    }
}

static void rollback_call_media_failure_owner(uint64_t biz_gen, uint64_t rtc_gen,
                                              xiaotai_media_status_t original_media_status,
                                              xiaotai_err_t pump_start_err)
{
    /* #144: NEVER commit TALKING. Keep media_ready false, roll back safely,
     * and record every cleanup/shutdown error independently without masking
     * the original failure. */
    const xiaotai_err_t pump_cleanup = (pump_start_err != XIAOTAI_OK) ? pump_start_err : stop_pump_if_running(rtc_gen);
    const xiaotai_media_status_t media_cleanup = stop_media_for_gen(rtc_gen);
    const xiaotai_err_t cloud_cleanup = stop_cloud_rtc(rtc_gen);

    live_diag_record_media_failure(biz_gen, original_media_status, media_cleanup, cloud_cleanup, pump_cleanup);

    live_lock_acquire();
    if (cloud_cleanup == XIAOTAI_ERR_BUSY && rtc_gen != 0U) {
        g_live.draining_rtc_gen = rtc_gen;
    }
    if (g_live.snap.call.generation == biz_gen) g_live.snap.call.media_ready = 0U;
    live_lock_release();
    finish_call_owner(biz_gen, XIAOTAI_UI_MEDIA_FAILED, false);
    if (cloud_cleanup == XIAOTAI_ERR_BUSY && rtc_gen != 0U) {
        arm_rtc_drain_retry_owner(rtc_gen);
    }
}

static xiaotai_err_t enqueue_ai_io(const live_ai_io_op_t *op);
static void try_commit_talking_owner(uint64_t gen);

static void confirm_timeout(void *ctx)
{
    live_lock_acquire();
    uint64_t gen = g_live.snap.call.generation;
    bool match = g_live.confirm_timer_id && (uintptr_t)gen == (uintptr_t)ctx;
    if (match) {
        g_live.confirm_timer_id = 0;
        g_live.peer_confirmed = true;
    }
    live_lock_release();
    if (match) try_commit_talking_owner(gen);
}

/* The callee confirms only after subscription. Older peers may omit the
 * confirmation, but the caller must still have both P2P and cloud answer. */
static void subscribe_call_owner(uint64_t gen)
{
    live_lock_acquire();
    bool incoming = g_live.snap.call.incoming;
    if (g_live.ai_io_stopping || g_live.snap.call.generation != gen ||
        !g_live.snap.call.cloud_connected || g_live.subscribing || g_live.subscribed ||
        (!incoming && !g_live.peer_answered)) {
        live_lock_release();
        return;
    }
    if (g_live.wechat && !g_live.confirmed) {
        live_lock_release();
        return;
    }
    if (!g_live.wechat && !incoming && !g_live.peer_confirmed) {
        uint32_t timer = g_live.confirm_timer_id;
        live_lock_release();
        if (timer) return;
        if (xiaotai_timer_start(CALL_SETTLE_MS, confirm_timeout, (void *)(uintptr_t)gen, &timer)) {
            finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        live_lock_acquire();
        g_live.confirm_timer_id = timer;
        live_lock_release();
        return;
    }
    g_live.subscribing = true;
    live_ai_io_op_t op = {.kind = LIVE_CALL_SUBSCRIBE, .biz_gen = gen, .rtc_gen = g_live.call_rtc_gen,
                          .cs = g_live.cloud_session, .cops = g_live.cloud_ops, .word = CALL_COMMAND};
    xiaotai_err_t err = XIAOTAI_OK;
    op.wechat = g_live.wechat;
    op.subscribe_video = g_live.call_down != 0;
    if (incoming && !op.wechat) {
        xiaotai_json_writer_t w;
        xiaotai_json_writer_init(&w, (char *)op.payload, sizeof op.payload);
        xiaotai_json_object_begin(&w, NULL);
        xiaotai_json_put_string(&w, "room_id", g_live.call_room);
        xiaotai_json_object_end(&w);
        err = xiaotai_json_writer_end(&w, &op.payload_len);
    }
    live_lock_release();
    if (err || enqueue_ai_io(&op)) finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
}

static void try_commit_talking_owner(uint64_t gen)
{
    bool ready = false;
    bool expired = false;
    bool video = false;
    uint64_t rtc_gen = 0U;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen &&
        (g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING || g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING)) {
        if (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us)) {
            expired = true;
        } else if (g_live.snap.call.previous_released == 1U &&
                   g_live.snap.call.cloud_connected == 1U &&
                   g_live.snap.call.media_ready == 1U) {
            ready = true;
            video = g_live.snap.call.video != 0U;
            rtc_gen = g_live.call_rtc_gen;
        }
    }
    const bool wechat = g_live.wechat;
    bool needs_subscription = !g_live.subscribed;
    live_lock_release();
    if (expired) {
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (needs_subscription) {
        subscribe_call_owner(gen);
        return;
    }
    if (!ready) return;

    const xiaotai_err_t pump_err =
        start_pump_for_gen(rtc_gen, wechat ? 0 : LIVE_AUDIO_STREAM_CALL,
                           video ? (wechat ? 1 : LIVE_VIDEO_STREAM_CAMERA) : LIVE_VIDEO_STREAM_NONE);
    if (pump_err != XIAOTAI_OK) {
        rollback_call_media_failure_owner(gen, rtc_gen, XIAOTAI_MEDIA_IO, pump_err);
        return;
    }

    bool expired_after_pump = false;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen &&
        g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING &&
        g_live.call_rtc_gen == rtc_gen) {
        if (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us)) {
            expired_after_pump = true;
        } else if (g_live.snap.call.previous_released == 1U &&
                   g_live.snap.call.cloud_connected == 1U &&
                   g_live.snap.call.media_ready == 1U) {
            cancel_call_timers_locked();
            g_live.snap.call.state = XIAOTAI_UI_CALL_TALKING;
            g_live.snap.call.ringing = 0U;
            g_live.call_talk_start_us = xiaotai_time_us();
            live_publish_locked();
        }
    }
    live_lock_release();
    if (expired_after_pump) {
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
    }
}

static void on_ring_timeout(void *ctx)
{
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    bool expired = false;
    live_lock_acquire();
    if (g_live.snap.call.generation == gen && g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING) {
        g_live.ring_timer_id = 0U;
        expired = true;
    }
    live_lock_release();
    if (!expired) {
        live_diag_count_stale();
        return;
    }
    /* RING_TIMEOUT leaves any existing foreground activity untouched! */
    finish_call_owner(gen, XIAOTAI_UI_RING_TIMEOUT, false);
}

static void on_answer_timeout(void *ctx)
{
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    bool expired = false;
    live_lock_acquire();
    if (g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    char room[64] = {0};
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    if (g_live.snap.call.generation == gen && deadline_expired(g_live.answer_deadline_us) &&
        (g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING ||
         g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING ||
         g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING)) {
        if (!g_live.snap.call.incoming) memcpy(room, g_live.call_room, sizeof room);
        g_live.answer_timer_id = 0U;
        ++s_view_depth;
        expired = true;
    }
    live_lock_release();
    if (!expired) {
        live_diag_count_stale();
        return;
    }
    finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
    if (room[0] && cs && cops.call_cancel) (void)cops.call_cancel(cs, room);
    live_lock_acquire();
    leave_view_locked();
    live_lock_release();
}

#define WECHAT_STAGE_MS 35000U

static xiaotai_err_t restart_answer_locked(uint64_t gen, uint32_t ms)
{
    if (g_live.answer_timer_id) xiaotai_timer_cancel(g_live.answer_timer_id);
    g_live.answer_timer_id = 0;
    g_live.answer_deadline_us = xiaotai_time_us() + (int64_t)ms * 1000;
    return xiaotai_timer_start(ms, on_answer_timeout, (void *)(uintptr_t)gen, &g_live.answer_timer_id);
}

/* Only the first verified answer exchanges the ringing budget for a connection budget. */
static void device_answer_owner(uint64_t gen)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || g_live.snap.call.generation != gen || g_live.wechat ||
        g_live.snap.call.state != XIAOTAI_UI_CALL_DIALING) {
        live_lock_release();
        return;
    }
    xiaotai_err_t err = XIAOTAI_OK;
    if (!g_live.peer_answered && !deadline_expired(g_live.answer_deadline_us)) {
        g_live.peer_answered = true;
        err = restart_answer_locked(gen, g_live.config.answer_timeout_ms);
    }
    live_lock_release();
    if (err) finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
    else try_commit_talking_owner(gen);
}

static void enter_call_connecting_owner(uint64_t gen)
{
    char peer_id[65];
    char room_id[64];
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;
    uint64_t rtc_gen = 0U;

    live_lock_acquire();
    if (g_live.snap.call.generation != gen || g_live.snap.call.state != XIAOTAI_UI_CALL_ANSWERING) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    if (g_live.snap.call.incoming != 0U &&
        (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
        live_lock_release();
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (g_live.draining_rtc_gen != 0U) {
        live_lock_release();
        return;
    }
    rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.call_rtc_gen = rtc_gen;
    g_live.snap.call.previous_released = 1U;
    g_live.snap.call.state = XIAOTAI_UI_CALL_CONNECTING;
    memcpy(peer_id, g_live.call_peer_id, sizeof peer_id);
    memcpy(room_id, g_live.call_room, sizeof room_id);
    const bool wechat = g_live.wechat;
    const xiaotai_cloud_service_voip_ref ref = g_live.voip_ref;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    live_publish_locked();
    live_lock_release();

    /* Step 1: Start cloud connection using strictly monotonic RTC generation. */
    if (has_cloud) {
        xiaotai_cloud_service_access acc = {0};
        xiaotai_err_t cerr = XIAOTAI_OK;
        if (wechat) cerr = cops.voip_access ? cops.voip_access(cs, ref, &acc) : XIAOTAI_ERR_NOT_SUPPORTED;
        else if (cops.call_info) cerr = cops.call_info(cs, peer_id, room_id, &acc);
        if (cerr == XIAOTAI_OK) {
            live_lock_acquire();
            g_live.call_access_ref = acc.ref;
            g_live.call_has_access = true;
            live_lock_release();
            if (cops.rtc_start) cerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
        }
        if (cerr != XIAOTAI_OK) {
            finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        /* Re-verify this generation is still CONNECTING and before deadline. */
        live_lock_acquire();
        clear_older_draining_locked(rtc_gen);
        const bool still_connecting = g_live.snap.call.generation == gen &&
                                      g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING &&
                                      g_live.call_rtc_gen == rtc_gen;
        const bool expired = still_connecting && g_live.snap.call.incoming != 0U &&
                             (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us));
        live_lock_release();
        if (expired) {
            finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (!still_connecting) return;
    }

    /* Both call types start media only after confirmation and subscription. */
}

typedef struct {
    uint64_t generation;
    xiaotai_err_t result;
} handover_msg_t;

static void handover_complete_job(void *ctx)
{
    handover_msg_t *msg = (handover_msg_t *)ctx;
    const uint64_t gen = msg->generation;
    const xiaotai_err_t res = msg->result;
    xiaotai_mem_free(msg);
    live_session_on_handover_complete(gen, res);
}

static void teardown_orphaned_ending_ai_owner(void)
{
    bool teardown_ending_ai = false;
    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING) {
        clear_ai_handoff_locked();
        end_fg_activity_locked();
        teardown_ending_ai = true;
    }
    live_lock_release();
    if (teardown_ending_ai) teardown_fg_activity_owner();
}

static void continue_answer_after_view_owner(uint64_t gen, xiaotai_err_t drain_err_in)
{
    bool still_answering = false;
    bool ans_expired = false;
    bool defer = false;
    uint8_t down = 0U;
    xiaotai_video_mode_t mode = XIAOTAI_VIDEO_OFF;
    uint64_t prev_draining = 0U;

    live_lock_acquire();
    still_answering = !g_live.ai_io_stopping &&
                      g_live.handover_pending &&
                      g_live.handover_gen == gen &&
                      g_live.snap.call.generation == gen &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (still_answering) {
        ans_expired = g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us);
        defer = g_live.handover_defer;
        down = g_live.call_down;
        mode = g_live.call_video_mode;
        prev_draining = g_live.draining_rtc_gen;
    }
    live_lock_release();

    if (!still_answering) return;
    if (ans_expired) {
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        teardown_orphaned_ending_ai_owner();
        return;
    }
    if (drain_err_in != XIAOTAI_OK && drain_err_in != XIAOTAI_ERR_INVALID_STATE) {
        finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }

    const xiaotai_activity_t call_act = {
        .name = "call",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                     (mode != XIAOTAI_VIDEO_OFF ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                     (down ? XIAOTAI_RESOURCE_SCREEN : 0U),
        .revoked = on_call_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    const xiaotai_err_t act_err = xiaotai_activity_begin(&call_act, &act_id);
    if (act_err != XIAOTAI_OK) {
        finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        /* If start_answer_owner() cleared pending AI handoff while AI was ENDING
         * and activity_begin then failed, ensure AI never stays wedged in ENDING. */
        teardown_orphaned_ending_ai_owner();
        return;
    }

    uint64_t drain_gen = 0U;
    xiaotai_err_t drain_err = XIAOTAI_OK;
    live_lock_acquire();
    g_live.call_activity_id = act_id;
    still_answering = g_live.handover_pending &&
                      g_live.handover_gen == gen &&
                      g_live.snap.call.generation == gen &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (still_answering) {
        ans_expired = g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us);
        drain_gen = g_live.draining_rtc_gen;
        drain_err = g_live.handover_drain_err;
        g_live.handover_drain_err = XIAOTAI_OK;
    }
    live_lock_release();

    if (!still_answering) return;
    if (ans_expired) {
        finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (drain_err != XIAOTAI_OK) {
        finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }
    if (drain_gen != 0U) {
        if (drain_gen != prev_draining) {
            return;
        }
        const xiaotai_err_t recheck = recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            return;
        }
        if (recheck != XIAOTAI_OK) {
            finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        live_lock_acquire();
        still_answering = g_live.handover_pending &&
                          g_live.handover_gen == gen &&
                          g_live.snap.call.generation == gen &&
                          g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
        ans_expired = still_answering &&
                      (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us));
        drain_gen = g_live.draining_rtc_gen;
        live_lock_release();
        if (!still_answering) return;
        if (ans_expired) {
            finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (drain_gen != 0U) return;
    }

    if (!defer) {
        handover_msg_t *msg = (handover_msg_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*msg));
        if (!msg) {
            finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        msg->generation = gen;
        msg->result = XIAOTAI_OK;
        if (xiaotai_run(handover_complete_job, msg) != XIAOTAI_OK) {
            xiaotai_mem_free(msg);
            finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        }
    }
}

static void start_answer_owner(uint64_t gen)
{
    uint32_t answer_ms = 0U;
    bool ring_expired = false;

    live_lock_acquire();
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING || g_live.snap.call.generation != gen) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    const bool requested = g_live.snap.call.video;
    const bool use_caps = live_media_ops()->get_video_capabilities != NULL;
    const xiaotai_media_video_capabilities_t caps = g_live.caps;
    const video_query_t query = g_live.snap.call.video ? live_media_ops()->get_preferred_video_mode : NULL;
    if (deadline_expired(g_live.ring_deadline_us)) {
        ring_expired = true;
    } else {
        answer_ms = g_live.config.answer_timeout_ms;
    }
    live_lock_release();

    if (ring_expired) {
        finish_call_owner(gen, XIAOTAI_UI_RING_TIMEOUT, false);
        return;
    }

    uint8_t up = 0, down = 0;
    if (requested) live_video_pair(caps, true, &up, &down);
    const xiaotai_video_mode_t mode = use_caps ? up : preferred_video(query);
    /* Arm independent answer deadline timer BEFORE revoking existing activity
     * or entering ANSWERING. Refusing to proceed when timer allocation fails
     * ensures TALKING can never be committed without an active deadline. */
    const int64_t ans_deadline = xiaotai_time_us() + (int64_t)answer_ms * 1000;
    uint32_t tid = 0U;
    if (xiaotai_timer_start(answer_ms, on_answer_timeout, (void *)(uintptr_t)gen, &tid) != XIAOTAI_OK) {
        finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }

    live_lock_acquire();
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING || g_live.snap.call.generation != gen) {
        live_lock_release();
        xiaotai_timer_cancel(tid);
        live_diag_count_stale();
        return;
    }
    if (g_live.ring_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.ring_timer_id);
        g_live.ring_timer_id = 0U;
    }
    g_live.ring_deadline_us = 0;
    g_live.answer_timer_id = tid;
    g_live.answer_deadline_us = ans_deadline;
    g_live.call_down = down;
    g_live.call_video_mode = mode;
    g_live.snap.call.video = mode != XIAOTAI_VIDEO_OFF;
    g_live.snap.call.state = XIAOTAI_UI_CALL_ANSWERING;
    /* ringing stays set through incoming setup until TALKING or terminal exit. */
    g_live.snap.call.previous_released = 0U;
    g_live.snap.call.cloud_connected = 0U;
    g_live.snap.call.media_ready = 0U;
    g_live.handover_pending = true;
    g_live.handover_gen = gen;
    g_live.handover_drain_err = XIAOTAI_OK;
    /* Answer preemption immediately cancels and wipes any pending AI handoff
     * (including room password) so old handoffs never swallow answer handover. */
    const bool ai_was_ending = g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING;
    const uint64_t ai_ending_gen = g_live.snap.ai.generation;
    clear_ai_handoff_locked();
    if (ai_was_ending) g_live.ai_handoff_cancel_biz_gen = ai_ending_gen;
    const bool view_active = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
                             g_live.view_closing || g_live.view_waiting_drain;
    if (view_active) {
        g_live.view_preempt_pending = false;
        g_live.view_answer_handover_gen = gen;
        live_publish_locked();
        live_lock_release();
        live_diag_count_handover_req();
        begin_view_teardown_owner();
        return;
    }
    live_publish_locked();
    live_lock_release();

    live_diag_count_handover_req();
    continue_answer_after_view_owner(gen, XIAOTAI_OK);
}

static void live_session_on_handover_complete_impl(uint64_t generation, xiaotai_err_t result)
{
    bool valid = false;
    bool expired = false;
    bool needs_recheck = false;

    live_lock_acquire();
    valid = g_live.handover_pending &&
            g_live.handover_gen == generation &&
            g_live.snap.call.generation == generation &&
            g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (valid) {
        if (g_live.snap.call.incoming != 0U &&
            (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
            expired = true;
            g_live.handover_pending = false;
            g_live.handover_gen = 0U;
        } else if (result == XIAOTAI_OK && g_live.draining_rtc_gen != 0U) {
            needs_recheck = true;
        } else {
            g_live.handover_pending = false;
            g_live.handover_gen = 0U;
        }
    }
    live_lock_release();

    if (!valid) {
        live_diag_count_stale();
        return;
    }
    if (expired) {
        finish_call_owner(generation, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (needs_recheck) {
        const xiaotai_err_t recheck = recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            /* Previous RTC is still draining; keep waiting for its CLOSED event. */
            return;
        }
        if (recheck != XIAOTAI_OK) {
            finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        bool still_valid = false;
        bool late_expired = false;
        bool still_draining = false;
        live_lock_acquire();
        still_valid = g_live.handover_pending &&
                      g_live.handover_gen == generation &&
                      g_live.snap.call.generation == generation &&
                      g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING;
        if (still_valid) {
            if (g_live.snap.call.incoming != 0U &&
                (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
                late_expired = true;
                g_live.handover_pending = false;
                g_live.handover_gen = 0U;
            } else if (g_live.draining_rtc_gen != 0U) {
                still_draining = true;
            } else {
                g_live.handover_pending = false;
                g_live.handover_gen = 0U;
            }
        }
        live_lock_release();
        if (!still_valid) return;
        if (late_expired) {
            finish_call_owner(generation, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (still_draining) return;
    }
    if (result != XIAOTAI_OK) {
        finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }
    live_diag_count_handover_done();
    enter_call_connecting_owner(generation);
}

void live_session_on_handover_complete(uint64_t generation, xiaotai_err_t result)
{
    if (!enter_operation()) return;
    live_session_on_handover_complete_impl(generation, result);
    leave_operation();
}

/* ------------------------------------------- AI / Room / View / Dial ops */

static void format_ai_request_id(uint64_t rtc_gen, char out[XIAOTAI_AI_WIRE_REQUEST_ID_MAX])
{
    static const char hex[] = "0123456789abcdef";
    uint64_t x = ((uint64_t)xiaotai_time_us() << 16) ^ (rtc_gen * UINT64_C(0x9E3779B97F4A7C15));
    if (x == 0U) x = rtc_gen ? rtc_gen : 1U;
    for (unsigned i = 0U; i < 16U; ++i) {
        out[i] = hex[(x >> ((15U - i) * 4U)) & 0xFU];
    }
    out[16] = '\0';
}

static void fail_ai_session_owner(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err,
                                  bool stop_rtc)
{
    bool matched = false;
    bool rtc_started = false;
    live_lock_acquire();
    if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.snap.ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen) {
        matched = true;
        rtc_started = g_live.fg_rtc_started;
        if (stop_rtc && rtc_gen != 0U && rtc_started && g_live.ai_io_running) {
            g_live.ai_cancel_drain_rtc_gen = rtc_gen;
        }
        g_live.fg_rtc_gen = 0U;
        g_live.fg_rtc_started = false;
        g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        g_live.snap.ai.elapsed_s = 0U;
        g_live.ai_start_us = 0;
        g_live.fg_has_access = false;
        clear_ai_protocol_locked();
        clear_ai_handoff_locked();
        ++g_live.snap.last_failures;
        end_fg_activity_locked();
        live_publish_locked();
    }
    live_lock_release();

    if (!matched) {
        live_diag_count_stale();
        return;
    }

    XIAOTAI_LOGW(LIVE_TAG, "ai %s failed: gen=%llu rtc_gen=%llu err=%d",
                 stage ? stage : "unknown", (unsigned long long)biz_gen, (unsigned long long)rtc_gen, (int)err);
    if (rtc_gen != 0U) {
        (void)stop_pump_if_running(rtc_gen);
        (void)stop_media_for_gen(rtc_gen);
        if (stop_rtc && rtc_started) {
            const xiaotai_err_t rtc_err = stop_cloud_rtc(rtc_gen);
            live_lock_acquire();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                g_live.draining_rtc_gen = rtc_gen;
                g_live.handover_drain_err = XIAOTAI_OK;
            } else {
                if (g_live.draining_rtc_gen == rtc_gen) {
                    g_live.draining_rtc_gen = 0U;
                    cancel_rtc_drain_timer_if_idle_locked();
                }
                if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            live_lock_release();
            if (rtc_err == XIAOTAI_ERR_BUSY) {
                arm_rtc_drain_retry_owner(rtc_gen);
            }
        }
    }
}

static void flush_pending_ai_fail_owner(void)
{
    bool has_fail = false;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    const char *stage = NULL;
    xiaotai_err_t err = XIAOTAI_OK;
    bool stop_rtc = false;

    live_lock_acquire();
    if (g_live.ai_fail_pending) {
        has_fail = true;
        biz_gen = g_live.ai_fail_biz_gen;
        rtc_gen = g_live.ai_fail_rtc_gen;
        stage = g_live.ai_fail_stage;
        err = g_live.ai_fail_err;
        stop_rtc = g_live.ai_fail_stop_rtc;
        g_live.ai_fail_pending = false;
        g_live.ai_fail_biz_gen = 0U;
        g_live.ai_fail_rtc_gen = 0U;
        g_live.ai_fail_stage = NULL;
        g_live.ai_fail_err = XIAOTAI_OK;
        g_live.ai_fail_stop_rtc = false;
    }
    live_lock_release();

    if (has_fail) {
        fail_ai_session_owner(biz_gen, rtc_gen, stage, err, stop_rtc);
    }

    /* Owner safety net: if an earlier off-owner drain handoff hit a full
     * xiaotai_run queue, arm the 80ms drain retry timer here on owner. */
    live_lock_acquire();
    const bool need_drain_timer = !g_live.ai_io_stopping &&
                                  has_pending_drain_locked() &&
                                  g_live.drain_timer_id == 0U;
    live_lock_release();
    if (need_drain_timer) {
        arm_drain_retry_owner();
    }
}

static void ai_io_fail_job(void *ctx)
{
    (void)ctx;
    flush_pending_ai_fail_owner();
}

static void ai_handoff_done_job(void *ctx)
{
    (void)ctx;
    flush_pending_ai_handoff_owner();
}

static void ai_handoff_target_done_job(void *ctx)
{
    (void)ctx;
    flush_pending_ai_handoff_target_owner();
}

static void post_ai_handoff_done(uint64_t biz_gen, uint64_t rtc_gen, bool reply_failed)
{
    live_lock_acquire();
    const bool match = !g_live.ai_io_stopping &&
                       g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING &&
                       g_live.snap.ai.generation == biz_gen &&
                       g_live.fg_rtc_gen == rtc_gen;
    if (match) {
        g_live.ai_handoff_done_pending = true;
        g_live.ai_handoff_reply_failed = reply_failed;
    }
    live_lock_release();

    if (!match || !xiaotai_framework_active()) return;

    const int64_t deadline = xiaotai_time_us() + 500000LL;
    for (;;) {
        if (xiaotai_run(ai_handoff_done_job, NULL) == XIAOTAI_OK) return;
        live_lock_acquire();
        const bool still_pending = g_live.ai_handoff_done_pending && !g_live.ai_io_stopping;
        live_lock_release();
        if (!still_pending || !xiaotai_framework_active()) return;
        if (xiaotai_time_us() >= deadline) {
            request_drain_retry();
            return;
        }
        xiaotai_delay_ms(5U);
    }
}

static void post_ai_handoff_target_done(live_ai_handoff_kind_t kind, uint64_t biz_gen, uint64_t rtc_gen,
                                        uint64_t online_gen, xiaotai_err_t err, const char *stage,
                                        const char *call_room, const xiaotai_cloud_service_room *room,
                                        const xiaotai_cloud_service_access_ref *access_ref)
{
    bool post = false;
    live_lock_acquire();
    g_live.ai_handoff_target_inflight = false;
    if (!g_live.ai_io_stopping) {
        g_live.ai_handoff_target_done_pending = true;
        g_live.ai_handoff_target_kind = kind;
        g_live.ai_handoff_target_biz_gen = biz_gen;
        g_live.ai_handoff_target_rtc_gen = rtc_gen;
        g_live.ai_handoff_target_online_gen = online_gen;
        g_live.ai_handoff_target_err = err;
        g_live.ai_handoff_target_stage = stage;
        if (call_room && call_room[0]) {
            live_copy_utf8(g_live.ai_handoff_target_call_room, sizeof g_live.ai_handoff_target_call_room, call_room);
        } else {
            g_live.ai_handoff_target_call_room[0] = '\0';
        }
        if (room) g_live.ai_handoff_target_room = *room;
        else memset(&g_live.ai_handoff_target_room, 0, sizeof g_live.ai_handoff_target_room);
        if (access_ref) g_live.ai_handoff_target_access_ref = *access_ref;
        else memset(&g_live.ai_handoff_target_access_ref, 0, sizeof g_live.ai_handoff_target_access_ref);
        post = true;
    }
    live_lock_release();

    if (!post || !xiaotai_framework_active()) return;

    const int64_t deadline = xiaotai_time_us() + 500000LL;
    for (;;) {
        if (xiaotai_run(ai_handoff_target_done_job, NULL) == XIAOTAI_OK) return;
        live_lock_acquire();
        const bool still_pending = g_live.ai_handoff_target_done_pending && !g_live.ai_io_stopping;
        live_lock_release();
        if (!still_pending || !xiaotai_framework_active()) return;
        if (xiaotai_time_us() >= deadline) {
            request_drain_retry();
            return;
        }
        xiaotai_delay_ms(5U);
    }
}

static void post_ai_io_fail(uint64_t biz_gen, uint64_t rtc_gen, const char *stage, xiaotai_err_t err, bool stop_rtc)
{
    /* Static failure slot inside g_live: zero heap allocation (immune to OOM). */
    live_lock_acquire();
    const bool match = !g_live.ai_io_stopping &&
                       g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                       g_live.snap.ai.generation == biz_gen &&
                       g_live.fg_rtc_gen == rtc_gen;
    if (match) {
        g_live.ai_fail_pending = true;
        g_live.ai_fail_biz_gen = biz_gen;
        g_live.ai_fail_rtc_gen = rtc_gen;
        g_live.ai_fail_stage = stage;
        g_live.ai_fail_err = err;
        g_live.ai_fail_stop_rtc = stop_rtc;
    }
    live_lock_release();

    if (!match || !xiaotai_framework_active()) return;

    const int64_t deadline = xiaotai_time_us() + 500000LL;
    for (;;) {
        if (xiaotai_run(ai_io_fail_job, NULL) == XIAOTAI_OK) return;
        live_lock_acquire();
        const bool still_pending = g_live.ai_fail_pending &&
                                   g_live.ai_fail_biz_gen == biz_gen &&
                                   g_live.ai_fail_rtc_gen == rtc_gen &&
                                   !g_live.ai_io_stopping;
        live_lock_release();
        if (!still_pending || !xiaotai_framework_active() || xiaotai_time_us() >= deadline) {
            if (still_pending) {
                XIAOTAI_LOGW(LIVE_TAG, "ai %s fail owner notify deferred to watchdog: gen=%llu err=%d",
                             stage ? stage : "unknown", (unsigned long long)biz_gen, (int)err);
            }
            return;
        }
        xiaotai_delay_ms(5U);
    }
}

/* Re-issue real RTC_IDLE drain from ai_io_worker after BUSINESS is released so
 * a hangup/cancel during rtc_subscribe_audio or rtc_send_command never leaves
 * the old RTC occupying the cloud_rtc slot. */
static void drain_cancelled_rtc_worker(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *cops,
                                       uint64_t rtc_gen)
{
    if (!cs || !cops || !cops->rtc_start || rtc_gen == 0U) return;
    const int64_t deadline = xiaotai_time_us() + 2000000LL;
    bool timer_requested = false;
    for (;;) {
        const xiaotai_err_t rtc_err = cops->rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen);
        bool complete_handover = false;
        uint64_t hgen = 0U;
        bool stop_retry = false;
        bool arm_early = false;

        live_lock_acquire();
        if (rtc_err == XIAOTAI_OK) {
            if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            if (g_live.draining_rtc_gen == rtc_gen &&
                !(g_live.view_waiting_drain && g_live.fg_rtc_gen == rtc_gen)) {
                g_live.draining_rtc_gen = 0U;
                complete_handover = g_live.handover_pending &&
                                    !g_live.handover_defer &&
                                    g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
                                    g_live.handover_gen == g_live.snap.call.generation;
                hgen = g_live.handover_gen;
            }
            stop_retry = true;
        } else if (rtc_err != XIAOTAI_ERR_BUSY) {
            if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            if (g_live.draining_rtc_gen == rtc_gen &&
                !(g_live.view_waiting_drain && g_live.fg_rtc_gen == rtc_gen)) {
                g_live.draining_rtc_gen = 0U;
            }
            if (g_live.handover_pending && rtc_err != XIAOTAI_ERR_INVALID_STATE) {
                g_live.handover_drain_err = rtc_err;
            }
            stop_retry = true;
        } else {
            if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < rtc_gen) {
                g_live.draining_rtc_gen = rtc_gen;
                g_live.handover_drain_err = XIAOTAI_OK;
            }
            arm_early = !timer_requested && !g_live.ai_io_stopping && g_live.draining_rtc_gen == rtc_gen &&
                        g_live.drain_timer_id == 0U;
            stop_retry = g_live.ai_io_stopping || (g_live.draining_rtc_gen != rtc_gen);
        }
        live_lock_release();

        if (complete_handover && hgen != 0U) {
            (void)xiaotai_live_complete_handover(hgen, XIAOTAI_OK);
        }
        if (stop_retry) return;
        if (arm_early) {
            timer_requested = true;
            request_rtc_drain_retry(rtc_gen);
        }
        if (xiaotai_time_us() >= deadline) {
            /* Re-verify owner drain timer is armed before exiting worker. */
            request_rtc_drain_retry(rtc_gen);
            return;
        }
        xiaotai_delay_ms(10U);
    }
}

static void post_op_drain_if_needed(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *cops,
                                    uint64_t op_rtc_gen)
{
    uint64_t drain_gen = 0U;
    live_lock_acquire();
    if (!g_live.ai_io_stopping && g_live.ai_cancel_drain_rtc_gen != 0U &&
        (op_rtc_gen == 0U || g_live.ai_cancel_drain_rtc_gen <= op_rtc_gen)) {
        drain_gen = g_live.ai_cancel_drain_rtc_gen;
        g_live.ai_cancel_drain_rtc_gen = 0U;
        if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < drain_gen) {
            g_live.draining_rtc_gen = drain_gen;
        }
    }
    live_lock_release();
    if (drain_gen != 0U) {
        drain_cancelled_rtc_worker(cs, cops, drain_gen);
    }
}

static void fail_room_owner(uint64_t rtc, const char *stage, int err);

static void room_left(void *ctx)
{
    live_lock_acquire();
    bool match = g_live.leaving && (uintptr_t)g_live.fg_rtc_gen == (uintptr_t)ctx;
    if (match) end_fg_activity_locked();
    live_lock_release();
    if (match) teardown_fg_activity_owner();
}

static void wire_failed(void *ctx)
{
    live_lock_acquire();
    uint64_t rtc = g_live.fg_rtc_gen;
    uint64_t gen = g_live.snap.call.generation;
    bool call = g_live.call_rtc_gen && (uintptr_t)g_live.call_rtc_gen == (uintptr_t)ctx;
    live_lock_release();
    if (call) finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
    else if ((uintptr_t)rtc == (uintptr_t)ctx) fail_room_owner(rtc, "command", XIAOTAI_FAIL);
}

static void call_subscribed_owner(void *ctx)
{
    live_lock_acquire();
    uint64_t rtc = g_live.call_rtc_gen;
    uint64_t biz_gen = g_live.snap.call.generation;
    if (!rtc || (uintptr_t)rtc != (uintptr_t)ctx || !g_live.subscribing || g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    if (!g_live.snap.call.cloud_connected || deadline_expired(g_live.answer_deadline_us)) {
        bool connected = g_live.snap.call.cloud_connected;
        live_lock_release();
        finish_call_owner(biz_gen, connected ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_CLOUD_FAILED, true);
        return;
    }
    g_live.subscribed = true;
    g_live.subscribing = false;
    const bool wechat = g_live.wechat;
    g_live.snap.call.state = XIAOTAI_UI_CALL_CONNECTING;
    const uint8_t down = g_live.call_down;
    const xiaotai_video_mode_t video = g_live.call_video_mode;
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_publish_locked();
    live_lock_release();
    const xiaotai_media_config_t mcfg = {
        .capture = true, .transmit = true, .decode_audio = true, .playback = true,
        .video = video, .down_video = down,
    };
    xiaotai_media_status_t mst = mops->prepare_profile
                                     ? mops->prepare_profile(rtc, &mcfg,
                                                             XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE)
                                     : XIAOTAI_MEDIA_OK;
    if (wechat) XIAOTAI_LOGI(LIVE_TAG, "wx media_prepare rtc=%llu video_mode=%u rc=%d",
                             (unsigned long long)rtc, (unsigned)video, (int)mst);
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_started = true;
        g_live.media_gen = rtc;
        bool stopping = g_live.ai_io_stopping;
        live_lock_release();
        /* Reset waits for this operation and owns the prepared pipeline. */
        if (stopping) return;
        if (mops->start) mst = mops->start(rtc);
        if (wechat) XIAOTAI_LOGI(LIVE_TAG, "wx media_start rtc=%llu video_mode=%u rc=%d",
                                 (unsigned long long)rtc, (unsigned)video, (int)mst);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        rollback_call_media_failure_owner(biz_gen, rtc, mst, XIAOTAI_OK);
        return;
    }
    live_lock_acquire();
    if (g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }
    if (g_live.snap.call.generation == biz_gen && g_live.call_rtc_gen == rtc) {
        g_live.snap.call.media_ready = 1U;
        live_publish_locked();
    }
    live_lock_release();
    try_commit_talking_owner(biz_gen);
}

static void call_subscribed(void *ctx)
{
    if (!enter_operation()) return;
    call_subscribed_owner(ctx);
    leave_operation();
}

static bool wire_current(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    bool match = !g_live.ai_io_stopping && (op->kind == LIVE_CALL_SUBSCRIBE
        ? g_live.call_rtc_gen == op->rtc_gen && g_live.subscribing
        : g_live.fg_rtc_gen == op->rtc_gen && g_live.snap.room.generation == op->biz_gen);
    live_lock_release();
    return match;
}

static void view_io_done_job(void *ctx)
{
    (void)ctx;
    if (!enter_operation()) return;
    flush_pending_view_io_owner();
    leave_operation();
}

static void post_view_io_done(uint64_t rtc_gen)
{
    if (!xiaotai_framework_active()) return;
    /* Fast-path delivery to owner. If the owner queue is transiently saturated,
     * the persistent view_*_done_pending slot and the owner-armed watchdog timer
     * (drain_timer_id) guarantee delivery without pinning ai_io_worker. */
    const int64_t deadline = xiaotai_time_us() + 100000LL;
    for (;;) {
        if (xiaotai_run(view_io_done_job, NULL) == XIAOTAI_OK) return;
        live_lock_acquire();
        const bool still_pending = !g_live.ai_io_stopping &&
                                   ((g_live.view_sub_done_pending && g_live.view_sub_done_rtc_gen == rtc_gen) ||
                                    (g_live.view_unsub_done_pending && g_live.view_unsub_done_rtc_gen == rtc_gen));
        live_lock_release();
        if (!still_pending || !xiaotai_framework_active() || xiaotai_time_us() >= deadline) {
            if (still_pending) {
                XIAOTAI_LOGW(LIVE_TAG, "view io done owner notify deferred to watchdog: rtc_gen=%llu",
                             (unsigned long long)rtc_gen);
            }
            return;
        }
        xiaotai_delay_ms(5U);
    }
}

static void execute_ai_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    switch (op->kind) {
    case LIVE_VIEW_SUBSCRIBE: {
        live_lock_acquire();
        const bool valid = !g_live.ai_io_stopping &&
                           !g_live.view_closing &&
                           g_live.view_subscribing &&
                           g_live.fg_rtc_gen == op->rtc_gen &&
                           g_live.snap.view.state == XIAOTAI_UI_SESSION_CONNECTING;
        if (!valid) {
            bool notify = false;
            if (g_live.fg_rtc_gen == op->rtc_gen && g_live.view_subscribing) {
                g_live.view_subscribing = false;
                if (g_live.view_closing && !g_live.ai_io_stopping) {
                    g_live.view_unsub_done_pending = true;
                    g_live.view_unsub_done_rtc_gen = op->rtc_gen;
                    notify = true;
                }
            }
            live_lock_release();
            if (notify) post_view_io_done(op->rtc_gen);
            return;
        }
        live_lock_release();

        const xiaotai_err_t serr = op->cops.rtc_subscribe_audio
            ? op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, LIVE_AUDIO_STREAM_VIEW_DOWN, true)
            : XIAOTAI_ERR_NOT_SUPPORTED;

        live_lock_acquire();
        const bool need_unsub_now = (serr == XIAOTAI_OK) &&
                                    (g_live.view_closing || g_live.ai_io_stopping ||
                                     g_live.fg_rtc_gen != op->rtc_gen ||
                                     g_live.snap.view.state != XIAOTAI_UI_SESSION_CONNECTING);
        live_lock_release();

        if (need_unsub_now && op->cops.rtc_subscribe_audio) {
            (void)op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, LIVE_AUDIO_STREAM_VIEW_DOWN, false);
        }

        live_lock_acquire();
        const bool match = g_live.fg_rtc_gen == op->rtc_gen;
        if (match) {
            g_live.view_subscribing = false;
            g_live.view_sub_done_pending = true;
            g_live.view_sub_done_rtc_gen = op->rtc_gen;
            g_live.view_sub_done_err = serr;
            g_live.view_sub_done_unsubscribed = need_unsub_now;
        }
        const bool should_post = match && !g_live.ai_io_stopping;
        live_lock_release();

        if (should_post) post_view_io_done(op->rtc_gen);
        return;
    }
    case LIVE_VIEW_UNSUBSCRIBE: {
        if (op->cops.rtc_subscribe_audio && op->cs && op->rtc_gen != 0U) {
            (void)op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, LIVE_AUDIO_STREAM_VIEW_DOWN, false);
        }
        live_lock_acquire();
        const bool match = g_live.fg_rtc_gen == op->rtc_gen;
        if (match) {
            g_live.view_unsubscribing = false;
            g_live.view_audio_subscribed = false;
            g_live.view_unsub_done_pending = true;
            g_live.view_unsub_done_rtc_gen = op->rtc_gen;
        }
        const bool should_post = match && !g_live.ai_io_stopping;
        live_lock_release();

        if (should_post) post_view_io_done(op->rtc_gen);
        return;
    }
    case LIVE_CALL_SUBSCRIBE:
    case LIVE_ROOM_LEAVE:
    case LIVE_ROOM_COMMAND: {
        if (!wire_current(op)) return;
        xiaotai_err_t e = XIAOTAI_OK;
        if (op->kind == LIVE_CALL_SUBSCRIBE) {
            e = op->cops.rtc_subscribe_audio
                ? op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, op->wechat ? 0 : LIVE_AUDIO_STREAM_CALL, true)
                : XIAOTAI_ERR_NOT_SUPPORTED;
        }
        if (!e && op->subscribe_video && wire_current(op)) {
            e = op->cops.rtc_subscribe_video
                ? op->cops.rtc_subscribe_video(op->cs, op->rtc_gen, op->wechat ? 1 : LIVE_VIDEO_STREAM_CAMERA, true)
                : XIAOTAI_ERR_NOT_SUPPORTED;
        }
        if (op->kind == LIVE_ROOM_LEAVE) {
            e = op->cops.room_rtc_leave ? op->cops.room_rtc_leave(op->cs, op->rtc_gen) : XIAOTAI_ERR_NOT_SUPPORTED;
        } else if (op->kind == LIVE_ROOM_COMMAND && op->join) {
            e = op->cops.room_rtc_join ? op->cops.room_rtc_join(op->cs, op->rtc_gen) : XIAOTAI_ERR_NOT_SUPPORTED;
        } else if (op->kind == LIVE_ROOM_COMMAND) {
            e = op->cops.room_rtc_mic ? op->cops.room_rtc_mic(op->cs, op->rtc_gen, op->talk)
                                      : XIAOTAI_ERR_NOT_SUPPORTED;
        } else if (!e && op->payload_len && wire_current(op)) {
            e = op->cops.rtc_send_command
                ? op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len)
                : XIAOTAI_ERR_NOT_SUPPORTED;
            if (op->kind == LIVE_CALL_SUBSCRIBE) XIAOTAI_LOGI(LIVE_TAG, "call tx 0x2000 err=%d", (int)e);
        }
        if (op->kind == LIVE_ROOM_LEAVE) {
            if (wire_current(op)) (void)xiaotai_run(room_left, (void *)(uintptr_t)op->rtc_gen);
        } else if (wire_current(op) && (e || op->kind == LIVE_CALL_SUBSCRIBE)) {
            if (e) XIAOTAI_LOGW(LIVE_TAG, "wire word=%u err=%d", (unsigned)op->word, (int)e);
            (void)xiaotai_run(e ? wire_failed : call_subscribed, (void *)(uintptr_t)op->rtc_gen);
        }
        if (!wire_current(op)) {
            live_lock_acquire();
            const bool need_drain = !g_live.ai_io_stopping && has_pending_drain_locked();
            live_lock_release();
            if (need_drain && xiaotai_run(owner_run_drain_job, NULL) != XIAOTAI_OK) {
                request_drain_retry();
            }
        }
        return;
    }
    case LIVE_AI_IO_CONNECT: {
        live_lock_acquire();
        const bool still_connecting = !g_live.ai_io_stopping &&
                                      g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                      g_live.snap.ai.generation == op->biz_gen &&
                                      g_live.fg_rtc_gen == op->rtc_gen;
        live_lock_release();
        if (!still_connecting) return;

        xiaotai_cloud_service_access acc = {0};
        xiaotai_err_t cerr = op->cops.ai_access ? op->cops.ai_access(op->cs, &acc) : XIAOTAI_OK;
        if (cerr != XIAOTAI_OK) {
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "ai_access", cerr, false);
            return;
        }

        char role_id[65] = {0};
        if (op->cops.ai_role_id) {
            const xiaotai_err_t rerr = op->cops.ai_role_id(op->cs, acc.ref, role_id, sizeof role_id);
            if (rerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai role_id read failed: gen=%llu err=%d", (unsigned long long)op->biz_gen,
                             (int)rerr);
                role_id[0] = '\0';
            }
        }

        uint64_t older_drain_gen = 0U;
        live_lock_acquire();
        const bool valid_before_rtc = !g_live.ai_io_stopping &&
                                      g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                      g_live.snap.ai.generation == op->biz_gen &&
                                      g_live.fg_rtc_gen == op->rtc_gen;
        if (valid_before_rtc) {
            g_live.fg_access_ref = acc.ref;
            g_live.fg_has_access = true;
            g_live.fg_rtc_started = true;
            live_copy_utf8(g_live.ai_role_id, sizeof g_live.ai_role_id, role_id);
            if (g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen < op->rtc_gen) {
                older_drain_gen = g_live.draining_rtc_gen;
            }
        }
        live_lock_release();
        if (!valid_before_rtc) {
            XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during ai_access: gen=%llu", (unsigned long long)op->biz_gen);
            return;
        }

        if (older_drain_gen != 0U) {
            drain_cancelled_rtc_worker(op->cs, &op->cops, older_drain_gen);
            live_lock_acquire();
            const bool still_valid = !g_live.ai_io_stopping &&
                                     g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                     g_live.snap.ai.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
            live_lock_release();
            if (!still_valid) return;
        }

        cerr = op->cops.rtc_start ? op->cops.rtc_start(op->cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, op->rtc_gen)
                                  : XIAOTAI_OK;
        if (cerr != XIAOTAI_OK) {
            live_lock_acquire();
            const uint64_t pending_drain = g_live.draining_rtc_gen;
            live_lock_release();
            if (pending_drain != 0U) {
                request_rtc_drain_retry(pending_drain);
            }
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "rtc_start", cerr, false);
            return;
        }

        live_lock_acquire();
        const bool valid_after_rtc = !g_live.ai_io_stopping &&
                                     g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                                     g_live.snap.ai.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        if (valid_after_rtc) {
            clear_older_draining_locked(op->rtc_gen);
        } else if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
            g_live.draining_rtc_gen = op->rtc_gen;
        }
        live_lock_release();

        if (!valid_after_rtc) {
            XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during rtc_start: gen=%llu rtc_gen=%llu",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
            drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
        }
        break;
    }
    case LIVE_AI_IO_HANDSHAKE: {
        live_lock_acquire();
        const bool still_waiting = !g_live.ai_io_stopping &&
                                   g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                   g_live.snap.ai.generation == op->biz_gen &&
                                   g_live.fg_rtc_gen == op->rtc_gen;
        live_lock_release();
        if (!still_waiting) {
            post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
            return;
        }

        xiaotai_err_t serr = XIAOTAI_OK;
        if (op->cops.rtc_subscribe_audio) {
            serr = op->cops.rtc_subscribe_audio(op->cs, op->rtc_gen, XIAOTAI_AI_WIRE_STREAM, true);
        }

        /* Re-verify cancellation AFTER rtc_subscribe_audio releases BUSINESS:
         * never send start_session for a hung-up session, and immediately issue
         * real RTC_IDLE drain so the old RTC cannot stay occupying the slot! */
        live_lock_acquire();
        const bool valid_after_sub = !g_live.ai_io_stopping &&
                                     g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                     g_live.snap.ai.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        if (!valid_after_sub && !g_live.ai_io_stopping) {
            if (g_live.ai_cancel_drain_rtc_gen == op->rtc_gen) {
                g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
                g_live.draining_rtc_gen = op->rtc_gen;
            }
        }
        live_lock_release();
        if (!valid_after_sub) {
            XIAOTAI_LOGI(LIVE_TAG, "ai cancelled during rtc_subscribe_audio: gen=%llu rtc_gen=%llu",
                         (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
            drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
            return;
        }
        if (serr != XIAOTAI_OK) {
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "rtc_subscribe_audio", serr, true);
            return;
        }

        const xiaotai_err_t cerr =
            op->cops.rtc_send_command
                ? op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len)
                : XIAOTAI_ERR_NOT_SUPPORTED;

        live_lock_acquire();
        const bool valid_after_cmd = !g_live.ai_io_stopping &&
                                     g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
                                     g_live.snap.ai.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        if (!valid_after_cmd && !g_live.ai_io_stopping) {
            if (g_live.ai_cancel_drain_rtc_gen == op->rtc_gen) {
                g_live.ai_cancel_drain_rtc_gen = 0U;
            }
            if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < op->rtc_gen) {
                g_live.draining_rtc_gen = op->rtc_gen;
            }
        }
        live_lock_release();
        if (!valid_after_cmd) {
            drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
            return;
        }
        if (cerr != XIAOTAI_OK) {
            post_ai_io_fail(op->biz_gen, op->rtc_gen, "start_session_send", cerr, true);
            return;
        }
        XIAOTAI_LOGI(LIVE_TAG, "ai start_session sent: gen=%llu rtc_gen=%llu",
                     (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen);
        break;
    }
    case LIVE_AI_IO_SEND_CMD: {
        live_lock_acquire();
        const bool still_active = !g_live.ai_io_stopping &&
                                  g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                                  g_live.snap.ai.generation == op->biz_gen &&
                                  g_live.fg_rtc_gen == op->rtc_gen;
        live_lock_release();
        if (!still_active) {
            post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
            return;
        }

        if (op->cops.rtc_send_command) {
            const xiaotai_err_t cerr =
                op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len);
            if (cerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai command send failed: gen=%llu rtc_gen=%llu word=0x%lx err=%d",
                             (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen,
                             (unsigned long)op->word, (int)cerr);
            }
        }
        post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
        break;
    }
    case LIVE_AI_IO_END_AND_STOP: {
        if (op->cs && op->cops.rtc_send_command && op->payload_len > 0U) {
            const xiaotai_err_t cerr =
                op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len);
            if (cerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai end_session send failed: gen=%llu rtc_gen=%llu err=%d",
                             (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)cerr);
            }
        }
        if (op->cs && op->cops.rtc_start && op->rtc_gen != 0U) {
            drain_cancelled_rtc_worker(op->cs, &op->cops, op->rtc_gen);
        }
        break;
    }
    case LIVE_AI_IO_TOOL_HANDOFF: {
        live_lock_acquire();
        const bool still_ending = !g_live.ai_io_stopping &&
                                  g_live.ai_handoff_pending &&
                                  g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING &&
                                  g_live.snap.ai.generation == op->biz_gen &&
                                  g_live.fg_rtc_gen == op->rtc_gen;
        live_lock_release();
        if (!still_ending) {
            post_op_drain_if_needed(op->cs, &op->cops, op->rtc_gen);
            return;
        }
        bool reply_failed = false;
        if (op->payload_len > 0U) {
            const xiaotai_err_t rerr =
                (op->cs && op->cops.rtc_send_command)
                    ? op->cops.rtc_send_command(op->cs, op->rtc_gen, op->word, op->payload, op->payload_len)
                    : XIAOTAI_ERR_NOT_SUPPORTED;
            if (rerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai tool reply send failed: gen=%llu rtc_gen=%llu err=%d",
                             (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)rerr);
                reply_failed = true;
            }
        }
        if (!reply_failed && op->cs && op->cops.rtc_send_command) {
            const xiaotai_err_t eerr = op->cops.rtc_send_command(
                op->cs, op->rtc_gen, XIAOTAI_AI_WIRE_COMMAND,
                (const uint8_t *)XIAOTAI_AI_WIRE_END_SESSION, sizeof(XIAOTAI_AI_WIRE_END_SESSION) - 1U);
            if (eerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai handoff end_session send failed: gen=%llu rtc_gen=%llu err=%d",
                             (unsigned long long)op->biz_gen, (unsigned long long)op->rtc_gen, (int)eerr);
            }
        }
        post_ai_handoff_done(op->biz_gen, op->rtc_gen, reply_failed);
        break;
    }
    case LIVE_AI_IO_HANDOFF_DIAL: {
        bool valid = false;
        bool still_open_offline = false;
        live_lock_acquire();
        const bool same_dial = !g_live.ai_io_stopping &&
                               g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                               g_live.snap.call.generation == op->biz_gen;
        valid = same_dial && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_dial && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid) {
            if (still_open_offline) {
                post_ai_handoff_target_done(op->wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
                                            op->biz_gen, op->rtc_gen, op->online_gen, XIAOTAI_ERR_INVALID_STATE, "offline",
                                            NULL, NULL, NULL);
            }
            return;
        }
        char room[64] = {0};
        xiaotai_err_t err = XIAOTAI_ERR_NOT_SUPPORTED;
        if (op->wechat) {
            XIAOTAI_LOGI(LIVE_TAG, "wx dial gen=%llu %s", (unsigned long long)op->biz_gen,
                         op->video ? "video" : "audio");
            if (op->cs && op->cops.voip_call && op->cops.voip_cancel) {
                err = op->cops.voip_call(op->cs, &op->handoff.wechat_contact, op->dir, op->biz_gen);
                if (err == XIAOTAI_OK) {
                    const voip_attempt_t attempt = {op->cs, op->cops.voip_cancel, op->biz_gen};
                    live_lock_acquire();
                    const bool same_wx = !g_live.ai_io_stopping && g_live.cloud_online &&
                                         g_live.online_gen == op->online_gen && g_live.wechat &&
                                         !g_live.snap.call.incoming && g_live.snap.call.generation == op->biz_gen &&
                                         (g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING ||
                                          g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING ||
                                          g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING ||
                                          g_live.snap.call.state == XIAOTAI_UI_CALL_TALKING);
                    const bool peer_ended = g_live.snap.call.generation == op->biz_gen &&
                                            g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
                                            (g_live.snap.call.end_reason == XIAOTAI_UI_PEER_CANCEL ||
                                             g_live.snap.call.end_reason == XIAOTAI_UI_PEER_REJECT ||
                                             g_live.snap.call.end_reason == XIAOTAI_UI_PEER_HANGUP);
                    if (same_wx) {
                        s_outgoing = attempt;
                    } else if (!peer_ended) {
                        s_cancel_pending = attempt;
                    }
                    live_lock_release();
                }
            }
        } else {
            if (op->cs && op->cops.call_request) {
                err = op->cops.call_request(op->cs, op->handoff.peer_id, op->video, room, sizeof room);
                if (err == XIAOTAI_OK && room[0] != '\0') {
                    live_lock_acquire();
                    const bool still_dial = !g_live.ai_io_stopping && g_live.cloud_online &&
                                            g_live.online_gen == op->online_gen &&
                                            g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                                            g_live.snap.call.generation == op->biz_gen;
                    live_lock_release();
                    if (!still_dial) {
                        /* Compensate immediately off-owner if user hung up, timed out,
                         * went offline, or reset while call_request was in-flight. */
                        if (op->cops.call_cancel) (void)op->cops.call_cancel(op->cs, room);
                        room[0] = '\0';
                        err = XIAOTAI_ERR_INVALID_STATE;
                    }
                }
            }
        }
        post_ai_handoff_target_done(op->wechat ? LIVE_AI_HANDOFF_WECHAT_CALL : LIVE_AI_HANDOFF_DEVICE_CALL,
                                    op->biz_gen, op->rtc_gen, op->online_gen, err, "dial", room, NULL, NULL);
        break;
    }
    case LIVE_AI_IO_HANDOFF_ROOM: {
        bool valid = false;
        bool still_open_offline = false;
        live_lock_acquire();
        const bool same_room = !g_live.ai_io_stopping &&
                               g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                               g_live.snap.room.generation == op->biz_gen &&
                               g_live.fg_rtc_gen == op->rtc_gen;
        valid = same_room && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_room && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid) {
            xiaotai_live_wipe(op->handoff.room_password, sizeof op->handoff.room_password);
            if (still_open_offline) {
                post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                            XIAOTAI_ERR_INVALID_STATE, "offline", NULL, NULL, NULL);
            }
            return;
        }
        xiaotai_cloud_service_room room = {0};
        xiaotai_cloud_service_access acc = {0};
        const char *stage = "join";
        xiaotai_err_t err = (op->cs && op->cops.room_join)
                                ? op->cops.room_join(op->cs, op->handoff.room_code, op->handoff.room_password)
                                : XIAOTAI_ERR_NOT_SUPPORTED;
        xiaotai_live_wipe(op->handoff.room_password, sizeof op->handoff.room_password);
        room_log(stage, err);

        /* Re-verify cancellation/online_gen after room_join before calling room_assignment. */
        live_lock_acquire();
        const bool same_after_join = !g_live.ai_io_stopping &&
                                     g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                     g_live.snap.room.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        valid = same_after_join && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_after_join && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid) {
            if (still_open_offline) {
                post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                            XIAOTAI_ERR_INVALID_STATE, "offline", NULL, NULL, NULL);
            }
            return;
        }

        if (err == XIAOTAI_OK) {
            stage = "assignment";
            err = (op->cs && op->cops.room_assignment) ? op->cops.room_assignment(op->cs, &room)
                                                       : XIAOTAI_ERR_NOT_SUPPORTED;
            room_log(stage, err);
        }
        if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || strcmp(room.code, op->handoff.room_code) != 0)) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }

        /* Re-verify cancellation/online_gen after room_assignment; NEVER write active_room
         * from worker (owner commits active_room only if still valid). */
        live_lock_acquire();
        const bool same_after_assign = !g_live.ai_io_stopping &&
                                       g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                       g_live.snap.room.generation == op->biz_gen &&
                                       g_live.fg_rtc_gen == op->rtc_gen;
        valid = same_after_assign && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_after_assign && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid) {
            if (still_open_offline) {
                post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                            XIAOTAI_ERR_INVALID_STATE, "offline", NULL, NULL, NULL);
            }
            return;
        }

        if (err == XIAOTAI_OK) {
            xiaotai_cloud_service_link link = {.room = room};
            memcpy(link.session_id, op->handoff.room_session_id, sizeof link.session_id);
            stage = "token";
            err = (op->cs && op->cops.room_connect) ? op->cops.room_connect(op->cs, &link, &acc)
                                                    : XIAOTAI_ERR_NOT_SUPPORTED;
            room_log(stage, err);
        }

        live_lock_acquire();
        const bool same_after_conn = !g_live.ai_io_stopping &&
                                     g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                     g_live.snap.room.generation == op->biz_gen &&
                                     g_live.fg_rtc_gen == op->rtc_gen;
        valid = same_after_conn && g_live.cloud_online && g_live.online_gen == op->online_gen;
        still_open_offline = same_after_conn && !valid;
        if (!valid && !still_open_offline) g_live.ai_handoff_target_inflight = false;
        live_lock_release();
        if (!valid && !still_open_offline) return;

        post_ai_handoff_target_done(LIVE_AI_HANDOFF_ROOM_JOIN, op->biz_gen, op->rtc_gen, op->online_gen,
                                    valid ? err : XIAOTAI_ERR_INVALID_STATE, valid ? stage : "offline", NULL, &room,
                                    &acc.ref);
        break;
    }
    case LIVE_AI_IO_CALL_CANCEL: {
        if (op->cs && op->cops.call_cancel && op->handoff.call_room[0] != '\0') {
            (void)op->cops.call_cancel(op->cs, op->handoff.call_room);
        }
        break;
    }
    default:
        break;
    }
}

static void ai_io_worker(void *arg)
{
    (void)arg;
    for (;;) {
        live_ai_io_op_t op;
        live_lock_acquire();
        if (g_live.ai_io_stopping || g_live.ai_io_count == 0U) {
            g_live.ai_io_running = false;
            live_lock_release();
            break;
        }
        op = g_live.ai_io_queue[g_live.ai_io_head];
        xiaotai_live_wipe(&g_live.ai_io_queue[g_live.ai_io_head], sizeof g_live.ai_io_queue[g_live.ai_io_head]);
        g_live.ai_io_head = (g_live.ai_io_head + 1U) % LIVE_AI_IO_CAP;
        --g_live.ai_io_count;
        const bool wire = op.kind == LIVE_CALL_SUBSCRIBE || op.kind == LIVE_ROOM_COMMAND ||
                          op.kind == LIVE_ROOM_LEAVE || op.kind == LIVE_VIEW_SUBSCRIBE ||
                          op.kind == LIVE_VIEW_UNSUBSCRIBE || op.kind == LIVE_AI_IO_TOOL_HANDOFF ||
                          op.kind == LIVE_AI_IO_HANDOFF_DIAL || op.kind == LIVE_AI_IO_HANDOFF_ROOM ||
                          op.kind == LIVE_AI_IO_CALL_CANCEL;
        if (wire) {
            ++s_wire_depth;
            ++s_view_depth;
        }
        live_lock_release();
        execute_ai_io_op(&op);
        if (wire) {
            live_lock_acquire();
            --s_wire_depth;
            leave_view_locked();
            live_lock_release();
        }
        xiaotai_live_wipe(&op, sizeof op);
    }
    if (atomic_load(&s_ai_io_sig_ready)) {
        xiaotai_signal_give(&s_ai_io_idle_sig);
    }
    xiaotai_task_exit();
}

static xiaotai_err_t enqueue_ai_io(const live_ai_io_op_t *op)
{
    if (!op) return XIAOTAI_ERR_INVALID_ARG;
    ensure_ai_io_sig();

    bool spawn = false;
    live_lock_acquire();
    if (g_live.ai_io_stopping) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (g_live.ai_io_count >= LIVE_AI_IO_CAP) {
        live_lock_release();
        return XIAOTAI_ERR_BUSY;
    }
    const size_t tail = (g_live.ai_io_head + g_live.ai_io_count) % LIVE_AI_IO_CAP;
    g_live.ai_io_queue[tail] = *op;
    ++g_live.ai_io_count;
    if (!g_live.ai_io_running) {
        g_live.ai_io_running = true;
        spawn = true;
    }
    live_lock_release();

    if (!spawn) return XIAOTAI_OK;

    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "live_ai_io",
        .entry = ai_io_worker,
        .arg = NULL,
        .stack_bytes = LIVE_AI_IO_STACK_BYTES,
        .stack = XIAOTAI_MEM_INTERNAL,
        .priority = LIVE_AI_IO_PRIORITY,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    if (err != XIAOTAI_OK) {
        live_lock_acquire();
        g_live.ai_io_running = false;
        if (g_live.ai_io_count > 0U) {
            const size_t last = (g_live.ai_io_head + g_live.ai_io_count - 1U) % LIVE_AI_IO_CAP;
            xiaotai_live_wipe(&g_live.ai_io_queue[last], sizeof g_live.ai_io_queue[last]);
            --g_live.ai_io_count;
        }
        live_lock_release();
        if (atomic_load(&s_ai_io_sig_ready)) {
            xiaotai_signal_give(&s_ai_io_idle_sig);
        }
    }
    return err;
}

static void on_ai_connect_timeout(void *ctx)
{
    flush_pending_ai_fail_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool rtc_started = false;
    bool timed_out = false;
    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
        g_live.fg_rtc_gen != 0U &&
        g_live.ai_connect_timer_gen == g_live.fg_rtc_gen &&
        (uint32_t)g_live.fg_rtc_gen == expected_lo &&
        !g_live.ai_handshake_sent) {
        g_live.ai_connect_timer_id = 0U;
        g_live.ai_connect_timer_gen = 0U;
        biz_gen = g_live.snap.ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        rtc_started = g_live.fg_rtc_started;
        timed_out = true;
    }
    live_lock_release();
    if (!timed_out) {
        live_diag_count_stale();
        return;
    }
    fail_ai_session_owner(biz_gen, rtc_gen, "connect_timeout", XIAOTAI_ERR_TIMEOUT, rtc_started);
}

static void on_ai_handshake_timeout(void *ctx)
{
    flush_pending_ai_fail_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool timed_out = false;
    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING &&
        g_live.fg_rtc_gen != 0U &&
        g_live.ai_handshake_timer_gen == g_live.fg_rtc_gen &&
        (uint32_t)g_live.fg_rtc_gen == expected_lo &&
        g_live.ai_handshake_sent &&
        !g_live.ai_handshake_acked) {
        g_live.ai_handshake_timer_id = 0U;
        g_live.ai_handshake_timer_gen = 0U;
        biz_gen = g_live.snap.ai.generation;
        rtc_gen = g_live.fg_rtc_gen;
        timed_out = true;
    }
    live_lock_release();
    if (!timed_out) {
        live_diag_count_stale();
        return;
    }
    fail_ai_session_owner(biz_gen, rtc_gen, "start_session_timeout", XIAOTAI_ERR_TIMEOUT, true);
}

static void start_ai_owner(void)
{
    live_lock_acquire();
    if (g_live.system_resetting ||
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    const uint64_t gen = live_alloc_gen_locked();
    live_lock_release();

    const xiaotai_activity_t ai_act = {
        .name = "ai",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .revoked = on_fg_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    const xiaotai_err_t act_err = xiaotai_activity_begin(&ai_act, &act_id);
    if (act_err != XIAOTAI_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai activity begin failed: gen=%llu err=%d", (unsigned long long)gen, (int)act_err);
        live_lock_acquire();
        ++g_live.snap.last_failures;
        live_publish_locked();
        live_lock_release();
        return;
    }

    live_lock_acquire();
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_activity_id = act_id;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_has_access = false;
    g_live.fg_rtc_started = false;
    clear_ai_protocol_locked();
    g_live.snap.ai.generation = gen;
    g_live.snap.ai.state = XIAOTAI_UI_SESSION_CONNECTING;
    g_live.snap.ai.elapsed_s = 0U;
    g_live.snap.ai_text[0] = '\0';
    g_live.snap.ai_emotion[0] = '\0';
    g_live.snap.no_memory = 0U;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    live_publish_locked();
    live_lock_release();

    XIAOTAI_LOGI(LIVE_TAG, "ai start: gen=%llu rtc_gen=%llu cloud=%u", (unsigned long long)gen,
                 (unsigned long long)rtc_gen, has_cloud ? 1U : 0U);

    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = true,
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE);
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        live_lock_release();
        if (mops->start) mst = mops->start(rtc_gen);
    }
    if (mst != XIAOTAI_MEDIA_OK) {
        XIAOTAI_LOGW(LIVE_TAG, "ai media start failed: gen=%llu rtc_gen=%llu status=%d",
                     (unsigned long long)gen, (unsigned long long)rtc_gen, (int)mst);
        (void)stop_media_for_gen(rtc_gen);
        live_lock_acquire();
        g_live.fg_rtc_gen = 0U;
        g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
        clear_ai_protocol_locked();
        if (mst == XIAOTAI_MEDIA_NO_MEMORY) g_live.snap.no_memory = 1U;
        ++g_live.snap.last_failures;
        end_fg_activity_locked();
        live_publish_locked();
        live_lock_release();
        return;
    }

    if (has_cloud) {
        live_lock_acquire();
        const uint32_t conn_timeout =
            g_live.ai_connect_timeout_ms ? g_live.ai_connect_timeout_ms : LIVE_AI_CONNECT_TIMEOUT_MS;
        live_lock_release();

        uint32_t tid = 0U;
        const xiaotai_err_t terr =
            xiaotai_timer_start(conn_timeout, on_ai_connect_timeout, (void *)(uintptr_t)(uint32_t)rtc_gen, &tid);
        if (terr != XIAOTAI_OK) {
            fail_ai_session_owner(gen, rtc_gen, "connect_timer", terr, false);
            return;
        }
        bool armed = false;
        live_lock_acquire();
        if (g_live.snap.ai.generation == gen &&
            g_live.fg_rtc_gen == rtc_gen &&
            g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
            cancel_ai_connect_timer_locked();
            g_live.ai_connect_timer_id = tid;
            g_live.ai_connect_timer_gen = rtc_gen;
            armed = true;
        }
        live_lock_release();
        if (!armed) {
            xiaotai_timer_cancel(tid);
            return;
        }

        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_CONNECT,
            .biz_gen = gen,
            .rtc_gen = rtc_gen,
            .cs = cs,
            .cops = cops,
        };
        const xiaotai_err_t qerr = enqueue_ai_io(&op);
        if (qerr != XIAOTAI_OK) {
            fail_ai_session_owner(gen, rtc_gen, "async_connect_enqueue", qerr, false);
        }
    } else {
        live_lock_acquire();
        if (g_live.snap.ai.generation == gen) {
            g_live.ai_handshake_acked = true;
            g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
            g_live.ai_start_us = xiaotai_time_us();
            ++g_live.snap.rounds;
            live_publish_locked();
        }
        live_lock_release();
    }
}

static void generate_room_password(uint64_t gen, char out[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U])
{
    uint64_t x = (uint64_t)xiaotai_time_us() ^ (gen * UINT64_C(0x9E3779B97F4A7C15));
    x ^= x >> 30;
    x *= UINT64_C(0xBF58476D1CE4E5B9);
    x ^= x >> 27;
    const unsigned v = (unsigned)(x % 10000U);
    out[0] = (char)('0' + ((v / 1000U) % 10U));
    out[1] = (char)('0' + ((v / 100U) % 10U));
    out[2] = (char)('0' + ((v / 10U) % 10U));
    out[3] = (char)('0' + (v % 10U));
    out[4] = '\0';
}

static void format_session_id(uint64_t gen, char out[33])
{
    static const char hex[] = "0123456789abcdef";
    uint64_t hi = (uint64_t)xiaotai_time_us() ^ UINT64_C(0xA5A55A5A12345678);
    uint64_t lo = gen ^ UINT64_C(0x0F0F1E1E2D2D3C3C);
    for (unsigned i = 0U; i < 16U; ++i) {
        out[i] = hex[(hi >> ((15U - i) * 4U)) & 0xFU];
        out[16U + i] = hex[(lo >> ((15U - i) * 4U)) & 0xFU];
    }
    out[32] = '\0';
}

static void room_log(const char *stage, int err)
{
    XIAOTAI_LOGI(LIVE_TAG, "room stage=%s err=%d", stage, err);
}

static void fail_room_owner(uint64_t rtc, const char *stage, int err)
{
    live_lock_acquire();
    bool match = rtc && g_live.fg_rtc_gen == rtc && g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE;
    if (match) {
        ++g_live.snap.last_failures;
        end_fg_activity_locked();
    }
    live_lock_release();
    if (match) {
        room_log(stage, err);
        teardown_fg_activity_owner();
    }
}

static void room_timeout(void *ctx)
{
    live_lock_acquire();
    uint64_t rtc = g_live.fg_rtc_gen;
    bool match = g_live.room_timer_id && (uintptr_t)rtc == (uintptr_t)ctx;
    if (match) g_live.room_timer_id = 0;
    live_lock_release();
    if (match) fail_room_owner(rtc, "handshake", XIAOTAI_ERR_TIMEOUT);
}

static void room_command(uint64_t rtc, bool join, bool talk)
{
    live_lock_acquire();
    if (g_live.fg_rtc_gen != rtc || (join && (g_live.join_sent ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_CONNECTING))) {
        live_lock_release();
        return;
    }
    live_ai_io_op_t op = {.kind = LIVE_ROOM_COMMAND, .join = join, .talk = talk, .biz_gen = g_live.snap.room.generation,
                          .rtc_gen = rtc, .cs = g_live.cloud_session, .cops = g_live.cloud_ops, .word = ROOM_COMMAND};
    if (join) g_live.join_sent = true;
    else {
        ++g_live.mic_request;
        g_live.mic_pending = true;
    }
    live_lock_release();
    const xiaotai_err_t e = enqueue_ai_io(&op);
    if (e) fail_room_owner(rtc, join ? "join_room" : "set_mic_state", e);
}

static void activate_room(uint64_t rtc_gen)
{
    live_lock_acquire();
    const xiaotai_live_media_ops_t *mops = live_media_ops();
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    xiaotai_cloud_service_link link = {.room = g_live.active_room};
    memcpy(link.session_id, g_live.room_session_id, sizeof link.session_id);
    live_lock_release();
    const xiaotai_media_config_t mcfg = {
        .capture = true,
        .transmit = false, /* starts listening */
        .decode_audio = true,
        .playback = true,
        .video = XIAOTAI_VIDEO_OFF,
    };
    xiaotai_media_status_t mst = XIAOTAI_MEDIA_OK;
    if (mops->prepare_profile) mst = mops->prepare_profile(rtc_gen, &mcfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE);
    if (mst == XIAOTAI_MEDIA_OK) {
        live_lock_acquire();
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        live_lock_release();
        if (mops->start) mst = mops->start(rtc_gen);
    }
    room_log("media", mst);
    if (mst != XIAOTAI_MEDIA_OK) {
        fail_room_owner(rtc_gen, "media", mst);
        return;
    }
    xiaotai_err_t err = start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_ROOM, LIVE_VIDEO_STREAM_NONE);
    if (!err) err = cops.room_presence ? cops.room_presence(cs, &link, XIAOTAI_CLOUD_SERVICE_JOINED)
                                        : XIAOTAI_ERR_NOT_SUPPORTED;
    live_lock_acquire();
    if (g_live.fg_rtc_gen == rtc_gen && g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING) {
        if (deadline_expired(g_live.room_deadline_us)) err = XIAOTAI_ERR_TIMEOUT;
        if (!err && !g_live.ai_io_stopping) {
            cancel_room_timer_locked();
            g_live.snap.room.state = XIAOTAI_UI_SESSION_ACTIVE;
            g_live.room_start_us = xiaotai_time_us();
            live_publish_locked();
        }
    }
    live_lock_release();
    if (err) fail_room_owner(rtc_gen, "presence", err);
}

static void start_room_join_owner(const char *join_code, const char *join_password, bool allow_create)
{
    const bool explicit_join = join_code != NULL && join_code[0] != '\0';
    live_lock_acquire();
    if (g_live.system_resetting ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const bool cloud_ready = has_cloud && cops.room_assignment != NULL &&
                             cops.room_connect != NULL && cops.rtc_start != NULL &&
                             (!explicit_join || cops.room_join != NULL);
    if (!cloud_ready) {
        ++g_live.snap.last_failures;
        live_publish_locked();
        live_lock_release();
        room_log("assignment", XIAOTAI_ERR_INVALID_STATE);
        return;
    }
    const uint64_t online = g_live.online_gen;
    const uint64_t gen = live_alloc_gen_locked();
    const uint32_t timeout = g_live.config.answer_timeout_ms < 10000U ? g_live.config.answer_timeout_ms : 10000U;
    live_lock_release();

    if (flush_pending_room_drain() == XIAOTAI_ERR_BUSY) {
        live_lock_acquire();
        ++g_live.snap.last_failures;
        live_publish_locked();
        live_lock_release();
        arm_drain_retry_owner();
        room_log("drain", XIAOTAI_ERR_BUSY);
        return;
    }

    const xiaotai_activity_t room_act = {
        .name = "room",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
        .revoked = on_fg_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    if (xiaotai_activity_begin(&room_act, &act_id) != XIAOTAI_OK) return;

    xiaotai_cloud_service_room room = {0};
    bool created_locally = false;
    char local_pw[XIAOTAI_UI_ROOM_PASSWORD_DIGITS + 1U] = {0};
    xiaotai_err_t err = XIAOTAI_OK;

    const char *stage = explicit_join ? "join" : "assignment";
    if (explicit_join) {
        /* Explicit code join (6+4 invite or voice join): NEVER fall back to
         * room_create or fabricate an assignment on any failure or mismatch! */
        err = cops.room_join(cs, join_code, join_password ? join_password : "");
        room_log(stage, err);
        if (err == XIAOTAI_OK) {
            stage = "assignment";
            err = cops.room_assignment(cs, &room);
            room_log(stage, err);
        }
        if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || strcmp(room.code, join_code) != 0)) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    } else {
        stage = "assignment";
        err = cops.room_assignment(cs, &room);
        room_log(stage, err);
        if (err == XIAOTAI_OK && !room.assigned) {
            if (!allow_create) {
                /* XIAOTAI_UI_ROOM_JOIN_ASSIGNED: strictly pre-assigned/recent
                 * room only; never create a room and clear any stale cached code. */
                live_lock_acquire();
                if (online == g_live.online_gen && !g_live.ai_io_stopping &&
                    g_live.snap.room.state == XIAOTAI_UI_SESSION_IDLE) {
                    const int64_t ver = room.version ? room.version : g_live.assignment_version;
                    if (ver >= g_live.assignment_version) {
                        g_live.assignment_version = ver;
                        g_live.snap.room_code[0] = '\0';
                    }
                }
                live_lock_release();
                err = XIAOTAI_ERR_NOT_FOUND;
            } else if (!cops.room_create) {
                err = XIAOTAI_ERR_INVALID_STATE;
            } else {
                generate_room_password(gen, local_pw);
                stage = "create";
                err = cops.room_create(cs, local_pw);
                room_log(stage, err);
                if (err == XIAOTAI_OK) {
                    stage = "assignment";
                    err = cops.room_assignment(cs, &room);
                    room_log(stage, err);
                }
                if (err == XIAOTAI_OK && (!room.assigned || !room.id[0] || !room.code[0])) {
                    err = XIAOTAI_ERR_INVALID_RESPONSE;
                }
                if (err == XIAOTAI_OK) created_locally = true;
            }
        } else if (err == XIAOTAI_OK && (!room.id[0] || !room.code[0])) {
            err = XIAOTAI_ERR_INVALID_RESPONSE;
        }
    }

    if (err != XIAOTAI_OK) {
        room_log(stage, err);
        live_lock_acquire();
        ++g_live.snap.last_failures;
        live_publish_locked();
        live_lock_release();
        xiaotai_live_wipe(local_pw, sizeof local_pw);
        xiaotai_activity_end(act_id);
        return;
    }

    char session_id[33];
    format_session_id(gen, session_id);
    xiaotai_cloud_service_link link = {.room = room};
    memcpy(link.session_id, session_id, sizeof link.session_id);

    live_lock_acquire();
    if (online != g_live.online_gen || room.version < g_live.assignment_version || g_live.ai_io_stopping) {
        live_lock_release();
        xiaotai_live_wipe(local_pw, sizeof local_pw);
        xiaotai_activity_end(act_id);
        return;
    }
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_activity_id = act_id;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_rtc_started = false;
    g_live.mic_request = 1;
    g_live.snap.room.generation = gen;
    g_live.snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
    g_live.snap.room.elapsed_s = 0U;
    g_live.active_room = room;
    g_live.room_online = g_live.online_gen;
    g_live.assignment_version = room.version;
    memcpy(g_live.room_session_id, session_id, sizeof g_live.room_session_id);
    live_copy_utf8(g_live.snap.room_code, sizeof g_live.snap.room_code, room.code);
    g_live.room_created_locally = created_locally;
    if (created_locally) {
        memcpy(g_live.room_local_password, local_pw, sizeof g_live.room_local_password);
    } else {
        xiaotai_live_wipe(g_live.room_local_password, sizeof g_live.room_local_password);
    }
    xiaotai_live_wipe(local_pw, sizeof local_pw);
    live_publish_locked();
    live_lock_release();

    xiaotai_cloud_service_access acc = {0};
    xiaotai_err_t cerr = cops.room_connect(cs, &link, &acc);
    room_log("token", cerr);
    if (cerr) {
        fail_room_owner(rtc_gen, "token", cerr);
        return;
    }
    uint32_t tid;
    cerr = xiaotai_timer_start(timeout, room_timeout, (void *)(uintptr_t)rtc_gen, &tid);
    if (cerr) {
        fail_room_owner(rtc_gen, "timer", cerr);
        return;
    }
    live_lock_acquire();
    g_live.room_timer_id = tid;
    g_live.room_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
    g_live.fg_access_ref = acc.ref;
    g_live.fg_has_access = true;
    g_live.fg_rtc_started = true;
    live_lock_release();
    (void)recheck_draining_rtc_owner();
    cerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
    room_log("rtc", cerr);
    if (cerr) fail_room_owner(rtc_gen, "rtc", cerr);
    else {
        live_lock_acquire();
        clear_older_draining_locked(rtc_gen);
        live_lock_release();
    }
}

static void start_room_owner(const xiaotai_ui_room_invite_t *invite, bool allow_create)
{
    start_room_join_owner(invite ? invite->code : NULL, invite ? invite->password : NULL, allow_create);
}

static bool view_connecting_locked(uint64_t biz_gen, uint64_t rtc_gen)
{
    return g_live.snap.view.state == XIAOTAI_UI_SESSION_CONNECTING &&
           g_live.snap.view.generation == biz_gen && g_live.fg_rtc_gen == rtc_gen &&
           !g_live.view_closing && !g_live.view_waiting_drain &&
           g_live.fg_activity_id != 0U;
}

static void record_view_diag_locked(uint64_t biz_gen, xiaotai_media_status_t orig_media,
                                    xiaotai_err_t sub_err, xiaotai_err_t pump_err)
{
    if (!g_live.view_teardown_has_diag) {
        g_live.view_teardown_has_diag = true;
        g_live.view_teardown_biz_gen = biz_gen;
        g_live.view_teardown_orig_media = orig_media;
        g_live.view_teardown_sub_err = sub_err;
        g_live.view_teardown_pump_err = pump_err;
    }
}

/* Step ⑤ of strict live_view teardown: release activity lease LAST after
 * unsub_14 -> pump_stop -> media_stop -> rtc_idle have all completed, then
 * hand off to any waiting higher-priority preemptor. */
static void complete_view_drain_owner(uint64_t rtc_gen, xiaotai_err_t drain_err)
{
    uint64_t answer_gen = 0U;
    bool has_preempt = false;
    xiaotai_ui_request_t preempt_req = {0};
    bool preempt_ext = false;

    live_lock_acquire();
    if (rtc_gen != 0U && g_live.draining_rtc_gen == rtc_gen) {
        g_live.draining_rtc_gen = 0U;
        cancel_rtc_drain_timer_if_idle_locked();
    }
    if (g_live.fg_rtc_gen == rtc_gen || rtc_gen == 0U) {
        g_live.fg_rtc_gen = 0U;
        g_live.fg_rtc_started = false;
        g_live.fg_has_access = false;
    }
    g_live.view_audio_playback = false;
    g_live.view_audio_subscribed = false;
    g_live.view_subscribing = false;
    g_live.view_unsubscribing = false;
    g_live.view_closing = false;
    g_live.view_waiting_drain = false;
    g_live.view_sub_done_pending = false;
    g_live.view_sub_done_rtc_gen = 0U;
    g_live.view_unsub_done_pending = false;
    g_live.view_unsub_done_rtc_gen = 0U;
    g_live.view_teardown_has_diag = false;
    g_live.snap.view.state = XIAOTAI_UI_SESSION_IDLE;
    g_live.snap.view.elapsed_s = 0U;
    g_live.snap.view_video = 0U;
    g_live.view_start_us = 0;
    end_fg_activity_locked();
    live_publish_locked();

    if (!g_live.ai_io_stopping) {
        answer_gen = g_live.view_answer_handover_gen;
        g_live.view_answer_handover_gen = 0U;
        if (answer_gen == 0U && g_live.view_preempt_pending) {
            has_preempt = true;
            preempt_req = g_live.view_preempt_req;
            preempt_ext = g_live.view_preempt_external;
        }
        g_live.view_preempt_pending = false;
    } else {
        g_live.view_answer_handover_gen = 0U;
        g_live.view_preempt_pending = false;
    }
    live_lock_release();

    if (answer_gen != 0U) {
        continue_answer_after_view_owner(answer_gen, drain_err);
    } else if (has_preempt) {
        live_session_dispatch_request_impl(&preempt_req, preempt_ext);
    }
}

/* Steps ② -> ③ -> ④ -> ⑤ of strict live_view teardown (Step ① unsub_14 already done). */
static void finish_view_teardown_owner(void)
{
    uint64_t rtc_gen = 0U;
    bool rtc_started = false;
    uint64_t biz_gen = 0U;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;
    bool stopping = false;
    bool has_diag = false;
    xiaotai_media_status_t orig_media = XIAOTAI_MEDIA_OK;
    xiaotai_err_t sub_err = XIAOTAI_OK;
    xiaotai_err_t pump_start_err = XIAOTAI_OK;

    live_lock_acquire();
    const bool open = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_closing;
    if (!open || (g_live.view_waiting_drain && !g_live.ai_io_stopping)) {
        live_lock_release();
        return;
    }
    g_live.view_waiting_drain = false;
    rtc_gen = g_live.fg_rtc_gen;
    rtc_started = g_live.fg_rtc_started || (g_live.ai_io_stopping && g_live.draining_rtc_gen == rtc_gen && rtc_gen != 0U);
    biz_gen = g_live.snap.view.generation;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    stopping = g_live.ai_io_stopping;
    has_diag = g_live.view_teardown_has_diag;
    orig_media = g_live.view_teardown_orig_media;
    sub_err = g_live.view_teardown_sub_err;
    pump_start_err = g_live.view_teardown_pump_err;
    g_live.view_teardown_has_diag = false;
    ++s_view_depth;
    live_lock_release();

    /* Step ②: Stop frame pump. */
    const xiaotai_err_t pump_stop_err = rtc_gen != 0U ? stop_pump_if_running(rtc_gen) : XIAOTAI_OK;
    /* Step ③: Stop media pipeline. */
    const xiaotai_media_status_t media_stop_st = rtc_gen != 0U ? stop_media_for_gen(rtc_gen) : XIAOTAI_MEDIA_OK;
    /* Step ④: Drain RTC_IDLE. */
    xiaotai_err_t rtc_err = XIAOTAI_OK;
    if (rtc_gen != 0U && rtc_started) {
        if (stopping) {
            for (;;) {
                rtc_err = has_cloud && cops.rtc_start
                    ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen) : XIAOTAI_OK;
                if (rtc_err != XIAOTAI_ERR_BUSY) break;
                xiaotai_delay_ms(5U);
            }
        } else {
            rtc_err = has_cloud && cops.rtc_start
                ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen) : XIAOTAI_OK;
        }
    }

    const xiaotai_err_t cloud_err = rtc_err != XIAOTAI_OK ? rtc_err : sub_err;
    const xiaotai_err_t pump_err = pump_start_err != XIAOTAI_OK ? pump_start_err : pump_stop_err;
    if (has_diag) {
        live_diag_record_media_failure(biz_gen, orig_media, media_stop_st, cloud_err, pump_err);
    }

    if (rtc_err == XIAOTAI_ERR_BUSY && !stopping && rtc_gen != 0U) {
        live_lock_acquire();
        g_live.fg_rtc_started = false;
        g_live.draining_rtc_gen = rtc_gen;
        g_live.handover_drain_err = XIAOTAI_OK;
        g_live.view_waiting_drain = true;
        leave_view_locked();
        live_lock_release();
        arm_drain_retry_owner();
        return;
    }

    complete_view_drain_owner(rtc_gen, rtc_err);
    live_lock_acquire();
    leave_view_locked();
    live_lock_release();
}

static void begin_view_teardown_owner(void)
{
    live_lock_acquire();
    const bool open = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
                      g_live.view_closing || g_live.view_waiting_drain;
    if (!open) {
        live_lock_release();
        return;
    }
    const bool was_closing = g_live.view_closing;
    g_live.view_closing = true;
    if (!was_closing && !g_live.ai_io_stopping) {
        live_publish_locked();
    }

    /* Re-entrant cancel while prepare/start/pump_start is on the stack:
     * NEVER call RTC_IDLE or activity_end early; outer unwind will finish in strict order. */
    if (g_live.fg_rtc_gen != 0U && s_view_starting == g_live.fg_rtc_gen) {
        live_lock_release();
        return;
    }
    /* Async subscribe(14, true) still in flight on ai_io_worker: worker will
     * see view_closing, immediately unsub 14 if subscribed, and post done. */
    if (g_live.view_subscribing) {
        live_lock_release();
        return;
    }
    /* Async unsubscribe(14, false) already in flight on ai_io_worker. */
    if (g_live.view_unsubscribing) {
        live_lock_release();
        return;
    }
    /* Waiting for BUSY RTC_IDLE drain retry (unless reset is forcing synchronous drain). */
    if (g_live.view_waiting_drain && !g_live.ai_io_stopping) {
        live_lock_release();
        return;
    }

    /* Step ①: Unsubscribe stream 14 off-owner (never block owner thread). */
    const bool need_unsub = g_live.view_audio_subscribed && g_live.fg_rtc_gen != 0U &&
                            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
                            g_live.cloud_ops.rtc_subscribe_audio != NULL;
    if (need_unsub) {
        if (!g_live.ai_io_stopping) {
            g_live.view_unsubscribing = true;
            live_ai_io_op_t op = {
                .kind = LIVE_VIEW_UNSUBSCRIBE,
                .biz_gen = g_live.snap.view.generation,
                .rtc_gen = g_live.fg_rtc_gen,
                .cs = g_live.cloud_session,
                .cops = g_live.cloud_ops,
            };
            live_lock_release();
            if (enqueue_ai_io(&op) == XIAOTAI_OK) {
                arm_drain_retry_owner();
                return;
            }
            live_lock_acquire();
            g_live.view_unsubscribing = false;
            if (!g_live.ai_io_stopping) {
                /* Fallback only if worker queue is unexpectedly saturated. */
                g_live.view_audio_subscribed = false;
                live_lock_release();
                finish_view_teardown_owner();
                return;
            }
        }
        /* Reset path after ai_io_worker is idle: complete Step ① before ②->⑤. */
        xiaotai_cloud_service_session *const cs = g_live.cloud_session;
        const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        const uint64_t rtc_gen = g_live.fg_rtc_gen;
        g_live.view_audio_subscribed = false;
        live_lock_release();
        if (cs && cops.rtc_subscribe_audio && rtc_gen != 0U) {
            (void)cops.rtc_subscribe_audio(cs, rtc_gen, LIVE_AUDIO_STREAM_VIEW_DOWN, false);
        }
        finish_view_teardown_owner();
        return;
    }

    live_lock_release();
    finish_view_teardown_owner();
}

static void flush_pending_view_io_owner(void)
{
    if (!enter_operation()) return;
    for (;;) {
        bool has_sub = false;
        bool has_unsub = false;
        uint64_t rtc_gen = 0U;
        uint64_t biz_gen = 0U;
        xiaotai_err_t sub_err = XIAOTAI_OK;
        bool already_unsub = false;
        bool closing = false;
        bool stopping = false;

        live_lock_acquire();
        if (g_live.ai_io_stopping) {
            live_lock_release();
            break;
        }
        if (g_live.view_sub_done_pending) {
            has_sub = true;
            rtc_gen = g_live.view_sub_done_rtc_gen;
            sub_err = g_live.view_sub_done_err;
            already_unsub = g_live.view_sub_done_unsubscribed;
            g_live.view_sub_done_pending = false;
            g_live.view_sub_done_rtc_gen = 0U;
            g_live.view_sub_done_err = XIAOTAI_OK;
            g_live.view_sub_done_unsubscribed = false;
            cancel_rtc_drain_timer_if_idle_locked();
            if (rtc_gen == 0U || g_live.fg_rtc_gen != rtc_gen) {
                has_sub = false;
            } else {
                biz_gen = g_live.snap.view.generation;
                closing = g_live.view_closing || g_live.snap.view.state != XIAOTAI_UI_SESSION_CONNECTING;
                stopping = g_live.ai_io_stopping;
            }
        } else if (g_live.view_unsub_done_pending) {
            has_unsub = true;
            rtc_gen = g_live.view_unsub_done_rtc_gen;
            g_live.view_unsub_done_pending = false;
            g_live.view_unsub_done_rtc_gen = 0U;
            cancel_rtc_drain_timer_if_idle_locked();
            if (rtc_gen == 0U || g_live.fg_rtc_gen != rtc_gen) {
                has_unsub = false;
            }
        }
        live_lock_release();

        if (!has_sub && !has_unsub) break;

        if (has_unsub) {
            finish_view_teardown_owner();
            continue;
        }

        /* Handle LIVE_VIEW_SUBSCRIBE completion on owner. */
        if (closing || stopping) {
            live_lock_acquire();
            if (g_live.fg_rtc_gen == rtc_gen) {
                g_live.view_audio_subscribed = (sub_err == XIAOTAI_OK && !already_unsub);
            }
            live_lock_release();
            begin_view_teardown_owner();
            continue;
        }
        if (sub_err != XIAOTAI_OK) {
            live_lock_acquire();
            if (g_live.fg_rtc_gen == rtc_gen) {
                g_live.view_audio_subscribed = false;
                record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, sub_err, XIAOTAI_OK);
            }
            live_lock_release();
            begin_view_teardown_owner();
            continue;
        }

        /* Stream 14 is now subscribed; start pump ONLY now (zero stream-10 misplay window). */
        live_lock_acquire();
        if (g_live.fg_rtc_gen != rtc_gen || g_live.view_closing || g_live.ai_io_stopping) {
            if (g_live.fg_rtc_gen == rtc_gen) g_live.view_audio_subscribed = true;
            live_lock_release();
            begin_view_teardown_owner();
            continue;
        }
        g_live.view_audio_subscribed = true;
        s_view_starting = rtc_gen;
        live_lock_release();

        const xiaotai_err_t pump_err = start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_CALL, LIVE_VIDEO_STREAM_CAMERA);

        live_lock_acquire();
        s_view_starting = 0U;
        if (pump_err == XIAOTAI_OK && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
            g_live.snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
            g_live.view_start_us = xiaotai_time_us();
            live_publish_locked();
            live_lock_release();
            continue;
        }
        if (pump_err != XIAOTAI_OK) {
            record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_OK, pump_err);
        }
        live_lock_release();
        begin_view_teardown_owner();
    }
    leave_operation();
}

/* Enter and leave with the live lock held. Owner callbacks can synchronously
 * re-enter with CONNECTED or ENDED while prepare/start/pump runs. */
static void connect_view_locked(uint64_t biz_gen, uint64_t rtc_gen)
{
    if (g_live.ai_io_stopping || !view_connecting_locked(biz_gen, rtc_gen) ||
        s_view_starting == rtc_gen || g_live.view_subscribing) return;
    ++s_view_depth;
    s_view_starting = rtc_gen;
    const xiaotai_video_mode_t mode = g_live.view_video_mode;
    const bool want_playback = g_live.view_audio_playback;
    xiaotai_cloud_service_session *const cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const xiaotai_live_media_ops_t media = *live_media_ops();
    const bool has_pump = (g_live.pump_ops.start && g_live.pump_ops.stop) ||
                          (g_live.assembly.pump_start && g_live.assembly.pump_stop);
    live_lock_release();

    const xiaotai_media_config_t config = {
        .capture = true,
        .transmit = true,
        .decode_audio = want_playback,
        .playback = want_playback,
        .video = mode,
    };
    xiaotai_err_t pump_err = XIAOTAI_OK;
    xiaotai_media_status_t status;
    if (!media.prepare_profile || !media.start || !media.stop) {
        status = XIAOTAI_MEDIA_UNSUPPORTED;
    } else if (!has_pump) {
        status = XIAOTAI_MEDIA_IO;
        pump_err = XIAOTAI_ERR_INVALID_STATE;
    } else {
        status = media.prepare_profile(rtc_gen, &config, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE);
    }

    const bool prepared = status == XIAOTAI_MEDIA_OK;
    live_lock_acquire();
    if (prepared && g_live.fg_rtc_gen == rtc_gen) {
        g_live.media_started = true;
        g_live.media_gen = rtc_gen;
        if (!g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
            live_lock_release();
            status = media.start(rtc_gen);
            live_lock_acquire();
        }
    }

    if (status == XIAOTAI_MEDIA_OK && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
        if (want_playback && has_cloud) {
            /* Never block owner thread on rtc_subscribe_audio(14, true), and
             * never start the pump before stream 14 subscription succeeds. */
            s_view_starting = 0U;
            g_live.view_subscribing = true;
            live_ai_io_op_t op = {
                .kind = LIVE_VIEW_SUBSCRIBE,
                .biz_gen = biz_gen,
                .rtc_gen = rtc_gen,
                .cs = cs,
                .cops = cops,
            };
            live_lock_release();
            const xiaotai_err_t qerr = enqueue_ai_io(&op);
            if (qerr == XIAOTAI_OK) {
                arm_drain_retry_owner();
            }
            live_lock_acquire();
            if (qerr != XIAOTAI_OK) {
                g_live.view_subscribing = false;
                record_view_diag_locked(biz_gen, XIAOTAI_MEDIA_IO, qerr, XIAOTAI_OK);
                live_lock_release();
                begin_view_teardown_owner();
                live_lock_acquire();
            }
            leave_view_locked();
            return;
        }
        /* Playback disabled or offline: no stream 14 subscribe required. */
        live_lock_release();
        pump_err = start_pump_for_gen(rtc_gen, LIVE_AUDIO_STREAM_CALL, LIVE_VIDEO_STREAM_CAMERA);
        if (pump_err != XIAOTAI_OK) status = XIAOTAI_MEDIA_IO;
        live_lock_acquire();
    }

    s_view_starting = 0U;
    if (status == XIAOTAI_MEDIA_OK && !g_live.ai_io_stopping && view_connecting_locked(biz_gen, rtc_gen)) {
        g_live.snap.view.state = XIAOTAI_UI_SESSION_ACTIVE;
        g_live.view_start_us = xiaotai_time_us();
        live_publish_locked();
    } else {
        if (status != XIAOTAI_MEDIA_OK || pump_err != XIAOTAI_OK) {
            record_view_diag_locked(biz_gen, status, XIAOTAI_OK, pump_err);
        }
        live_lock_release();
        begin_view_teardown_owner();
        live_lock_acquire();
    }
    leave_view_locked();
}

static void start_view_owner(void)
{
    live_lock_acquire();
    if (!g_live.registered || g_live.ai_io_stopping || g_live.system_resetting || s_view_depth ||
        g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.view_closing || g_live.view_waiting_drain ||
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
        (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE && g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING)) {
        live_lock_release();
        return;
    }
    ++s_view_depth;
    const uint64_t gen = live_alloc_gen_locked();
    const bool want_playback = !g_live.view_playback_disabled;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    const bool has_cloud = g_live.has_cloud_ops && cs != NULL;
    const video_query_t query = live_media_ops()->get_preferred_video_mode;
    live_lock_release();

    const xiaotai_video_mode_t mode = preferred_video(query);
    if (mode == XIAOTAI_VIDEO_OFF) {
        live_lock_acquire();
        g_live.snap.view.generation = gen;
        live_publish_locked();
        live_lock_release();
        live_diag_record_media_failure(gen, XIAOTAI_MEDIA_UNSUPPORTED, XIAOTAI_MEDIA_OK, XIAOTAI_OK, XIAOTAI_OK);
        goto done;
    }
    const xiaotai_activity_t act = {
        .name = "view",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_CAMERA | XIAOTAI_RESOURCE_LINK |
                     (want_playback ? XIAOTAI_RESOURCE_AUDIO_OUT : 0U),
        .revoked = on_fg_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    if (xiaotai_activity_begin(&act, &act_id) != XIAOTAI_OK) goto done;

    live_lock_acquire();
    const uint64_t rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.fg_activity_id = act_id;
    g_live.fg_rtc_gen = rtc_gen;
    g_live.fg_rtc_started = true;
    g_live.view_video_mode = mode;
    g_live.view_audio_playback = want_playback;
    g_live.view_audio_subscribed = false;
    g_live.view_subscribing = false;
    g_live.view_unsubscribing = false;
    g_live.view_closing = false;
    g_live.view_waiting_drain = false;
    g_live.view_teardown_has_diag = false;
    g_live.view_sub_done_pending = false;
    g_live.view_unsub_done_pending = false;
    g_live.view_preempt_pending = false;
    g_live.snap.view.generation = gen;
    g_live.snap.view.state = XIAOTAI_UI_SESSION_CONNECTING;
    g_live.snap.view_video = 1U;
    live_publish_locked();
    live_lock_release();

    if (has_cloud && cops.rtc_start) {
        (void)recheck_draining_rtc_owner();
        if (cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, rtc_gen) == XIAOTAI_OK) {
            live_lock_acquire();
            clear_older_draining_locked(rtc_gen);
            live_lock_release();
        } else {
            live_lock_acquire();
            g_live.fg_rtc_gen = 0U;
            g_live.fg_rtc_started = false;
            g_live.view_audio_playback = false;
            g_live.view_audio_subscribed = false;
            g_live.snap.view.state = XIAOTAI_UI_SESSION_IDLE;
            g_live.snap.view_video = 0U;
            end_fg_activity_locked();
            live_publish_locked();
            live_lock_release();
        }
    }
done:
    live_lock_acquire();
    leave_view_locked();
    live_lock_release();
}

static void sync_assignment(int64_t version)
{
    live_lock_acquire();
    const uint64_t online = g_live.online_gen;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t ops = g_live.cloud_ops;
    live_lock_release();
    xiaotai_cloud_service_room room = {0};
    if (!online || !cs || !ops.room_assignment || ops.room_assignment(cs, &room)) return;
    live_lock_acquire();
    if (!room.assigned && !room.version)
        room.version = version ? version : g_live.assignment_version;
    if (online == g_live.online_gen && !g_live.ai_io_stopping &&
        room.version >= version && room.version >= g_live.assignment_version) {
        g_live.assignment_version = room.version;
        if (g_live.snap.room.state == XIAOTAI_UI_SESSION_IDLE) {
            live_copy_utf8(g_live.snap.room_code, sizeof g_live.snap.room_code, room.assigned ? room.code : "");
            live_publish_locked();
        }
    }
    live_lock_release();
}

void live_room_signal(const xiaotai_cloud_service_room_signal *sig)
{
    if (!sig || !sig->online_generation || !enter_operation()) return;
    live_lock_acquire();
    const bool current = sig->online_generation == g_live.online_gen &&
                         sig->assignment_version >= g_live.assignment_version;
    const bool close = current && g_live.room_online == sig->online_generation && sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CLOSED &&
                       sig->room_id[0] && !strcmp(sig->room_id, g_live.active_room.id);
    const bool refresh = current && sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_ASSIGNMENT_CHANGED &&
                         (!sig->assignment_version || sig->assignment_version > g_live.assignment_version);
    if (close) {
        g_live.assignment_version = sig->assignment_version;
        end_fg_activity_locked();
    }
    live_lock_release();
    if (close) teardown_fg_activity_owner();
    else if (refresh) sync_assignment(sig->assignment_version);
    leave_operation();
}

static void refresh_members(uint64_t rtc)
{
    /* Owner-only staging. Publish only a complete single-revision read. */
    static xiaotai_ui_room_member_t next[100];
    live_lock_acquire();
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t ops = g_live.cloud_ops;
    const bool active = rtc == g_live.fg_rtc_gen && g_live.snap.room.state == XIAOTAI_UI_SESSION_ACTIVE;
    live_lock_release();
    if (!active || !cs || !ops.room_member_read) return;
    uint64_t revision = 0;
    uint16_t count = 0;
    for (uint16_t i = 0; ; ++i) {
        xiaotai_cloud_service_room_member m = {0};
        xiaotai_err_t e = ops.room_member_read(cs, rtc, revision, i, &m);
        if (!i && e == XIAOTAI_ERR_NOT_FOUND) break;
        if (e || !m.revision || m.count > sizeof next / sizeof *next || m.count <= i ||
            (i && (m.revision != revision || m.count != count))) return;
        revision = m.revision;
        count = m.count;
        live_copy_utf8(next[i].name, sizeof next[i].name, m.name);
        next[i].speaking = m.speaking;
        if (i + 1 == count) break;
    }
    live_lock_acquire();
    if (rtc == g_live.fg_rtc_gen && !g_live.ai_io_stopping) {
        memcpy(g_live.members, next, count * sizeof *next);
        g_live.snap.room_members = g_live.member_count = count;
        live_publish_locked();
    }
    live_lock_release();
}

static void voip_owner(const xiaotai_cloud_service_voip_signal *sig)
{
    live_lock_acquire();
    if (g_live.ai_io_stopping || !sig->online_gen || sig->online_gen != g_live.online_gen ||
        sig->ref.opaque[0] != sig->online_gen || !sig->ref.opaque[1]) {
        live_lock_release();
        return;
    }
    /* A peer terminal event also frees its cloud slot. Do not carry that
     * retry into the next invitation while BUSINESS remains occupied. */
    for (unsigned i = 0; i < 2; ++i) {
        voip_rejection_t *pending = &s_reject_pending[i];
        if (!pending->session) continue;
        if (pending->ref.opaque[0] != sig->online_gen ||
            (sig->kind >= XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED &&
             !memcmp(&pending->ref, &sig->ref, sizeof sig->ref)))
            *pending = (voip_rejection_t){0};
    }
    const uint64_t gen = g_live.snap.call.generation;
    const uint8_t state = g_live.snap.call.state;
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING) {
        if (sig->attempt || !memcmp(&sig->ref, &g_live.last_incoming, sizeof sig->ref) ||
            !memcmp(&sig->ref, &g_live.voip_ref, sizeof sig->ref)) {
            live_lock_release();
            return;
        }
        g_live.last_incoming = sig->ref;
        voip_rejection_t invitation = {g_live.cloud_session, g_live.cloud_ops.voip_reject, sig->ref,
                                       XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED};
        const bool busy = state != XIAOTAI_UI_CALL_IDLE;
        const uint64_t incoming = live_alloc_gen_locked();
        uint32_t timer;
        if (busy || xiaotai_timer_start(g_live.config.ring_timeout_ms, on_ring_timeout,
                                        (void *)(uintptr_t)incoming, &timer)) {
            if (busy) {
                ++g_live.snap.call.busy_rejects;
                g_live.snap.call.second_reason = XIAOTAI_UI_BUSY_REJECT;
                live_publish_locked();
            }
            live_lock_release();
            invitation.reason = XIAOTAI_CLOUD_SERVICE_VOIP_BUSY;
            reject_voip_owner(invitation);
            return;
        }
        g_live.ring_timer_id = timer;
        g_live.ring_deadline_us = xiaotai_time_us() + (int64_t)g_live.config.ring_timeout_ms * 1000;
        s_outgoing = (voip_attempt_t){0};
        g_live.confirmed = false;
        g_live.wechat = true;
        g_live.call_online = sig->online_gen;
        g_live.call_room[0] = g_live.call_peer_id[0] = 0;
        s_incoming = invitation;
        g_live.voip_ref = sig->ref;
        g_live.snap.call = (xiaotai_ui_call_t){.state = XIAOTAI_UI_CALL_RINGING, .incoming = 1,
                                               .generation = incoming, .ringing = 1, .video = sig->video};
        live_copy_utf8(g_live.snap.call.peer, sizeof g_live.snap.call.peer, sig->name);
        live_publish_locked();
        live_lock_release();
        return;
    }
    const bool inflight_wx = g_live.ai_handoff_target_inflight && !g_live.snap.call.incoming &&
                             state == XIAOTAI_UI_CALL_DIALING && sig->attempt != 0U && sig->attempt == gen;
    if (!g_live.wechat || g_live.call_online != sig->online_gen ||
        (!inflight_wx && sig->attempt != s_outgoing.attempt) ||
        (g_live.voip_ref.opaque[1] && memcmp(&sig->ref, &g_live.voip_ref, sizeof sig->ref))) {
        live_lock_release();
        return;
    }
    if (inflight_wx && s_outgoing.attempt == 0U && g_live.has_cloud_ops && g_live.cloud_session &&
        g_live.cloud_ops.voip_cancel) {
        s_outgoing = (voip_attempt_t){g_live.cloud_session, g_live.cloud_ops.voip_cancel, gen};
    }
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && state == XIAOTAI_UI_CALL_DIALING) {
        if (deadline_expired(g_live.answer_deadline_us)) {
            live_lock_release();
            finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (restart_answer_locked(gen, WECHAT_STAGE_MS)) {
            live_lock_release();
            finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        if (!sig->video) {
            g_live.snap.call.video = 0;
            g_live.call_video_mode = XIAOTAI_VIDEO_OFF;
            g_live.call_down = 0;
        }
        g_live.voip_ref = sig->ref;
        g_live.peer_answered = true;
        g_live.snap.call.state = XIAOTAI_UI_CALL_ANSWERING;
        live_lock_release();
        if (recheck_draining_rtc_owner()) finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, true);
        else enter_call_connecting_owner(gen);
        return;
    }
    live_lock_release();
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED)
        finish_call_owner(gen, XIAOTAI_UI_PEER_CANCEL, true);
    else if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_REJECTED)
        finish_call_owner(gen, XIAOTAI_UI_PEER_REJECT, true);
    else if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_ENDED)
        finish_call_owner(gen, XIAOTAI_UI_PEER_HANGUP, true);
}

void live_voip_signal(const xiaotai_cloud_service_voip_signal *sig)
{
    if (!sig || !enter_operation()) return;
    voip_owner(sig);
    leave_operation();
}

static void publish_dial_failure(uint64_t gen)
{
    live_lock_acquire();
    g_live.snap.call = (xiaotai_ui_call_t){
        .generation = gen, .state = XIAOTAI_UI_CALL_IDLE, .end_reason = XIAOTAI_UI_CLOUD_FAILED};
    live_publish_locked();
    live_lock_release();
}

static void start_dial_core_owner(uint64_t book_gen, uint16_t index, uint8_t action,
                                  const xiaotai_cloud_service_voip_contact *wechat_override)
{
    const bool wechat = action == XIAOTAI_UI_WECHAT_AUDIO_DIAL || action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    const bool cancel_busy = wechat && flush_voip_cancel() == XIAOTAI_ERR_BUSY;
    if (cancel_busy) arm_drain_retry_owner();
    bool video = action != XIAOTAI_UI_DIAL && action != XIAOTAI_UI_WECHAT_AUDIO_DIAL;
    char peer_id[65] = {0};
    char peer_name[65] = {0};
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;

    live_lock_acquire();
    if (g_live.system_resetting || g_live.snap.ai.state || g_live.snap.room.state || g_live.snap.view.state ||
        g_live.snap.contacts_generation == 0U || book_gen != g_live.snap.contacts_generation ||
        (!wechat && index >= g_live.snap.device_count) || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        live_lock_release();
        return;
    }
    if (wechat && !wechat_override && !g_live.has_wechat) {
        g_live.guide = g_live.caps.screen_width ? XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM
                                                : XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE;
        live_publish_locked();
        live_lock_release();
        return;
    }
    const xiaotai_cloud_service_voip_contact contact = wechat_override ? *wechat_override : g_live.first_wechat;
    const uint64_t online = g_live.online_gen;
    const bool use_caps = live_media_ops()->get_video_capabilities != NULL;
    const xiaotai_media_video_capabilities_t caps = g_live.caps;
    if (wechat) memcpy(peer_name, contact.name, sizeof peer_name);
    else {
        memcpy(peer_id, g_live.devices[index].id, sizeof peer_id);
        memcpy(peer_name, g_live.devices[index].name, sizeof peer_name);
    }
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    const uint64_t gen = live_alloc_gen_locked();
    const video_query_t query = video ? live_media_ops()->get_preferred_video_mode : NULL;
    live_lock_release();

    if (cancel_busy) {
        publish_dial_failure(gen);
        return;
    }

    uint8_t up = 0, down = 0;
    if (video) live_video_pair(caps, action != XIAOTAI_UI_DEVICE_VIDEO_SENDONLY, &up, &down);
    const xiaotai_video_mode_t mode = use_caps ? up : preferred_video(query);
    video = mode != XIAOTAI_VIDEO_OFF;
    const xiaotai_activity_t call_act = {
        .name = "call",
        .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                     (video ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                     (down ? XIAOTAI_RESOURCE_SCREEN : 0U),
        .revoked = on_call_activity_revoked,
        .ctx = NULL,
        .generation = (uint32_t)gen,
    };
    uint32_t act_id = 0U;
    if (xiaotai_activity_begin(&call_act, &act_id) != XIAOTAI_OK) {
        publish_dial_failure(gen);
        return;
    }

    char room[64] = {0};
    if (has_cloud) {
        const uint8_t dir = down ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV :
                            video ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY : XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO;
        xiaotai_err_t err = XIAOTAI_ERR_NOT_SUPPORTED;
        if (wechat) XIAOTAI_LOGI(LIVE_TAG, "wx dial gen=%llu %s", (unsigned long long)gen,
                                 video ? "video" : "audio");
        if (wechat && online && cops.voip_call && cops.voip_cancel) err = cops.voip_call(cs, &contact, dir, gen);
        if (!wechat && cops.call_request) err = cops.call_request(cs, peer_id, video, room, sizeof room);
        if (err) {
            xiaotai_activity_end(act_id);
            publish_dial_failure(gen);
            return;
        }
    }

    live_lock_acquire();
    const voip_attempt_t outgoing = {cs, cops.voip_cancel, gen};
    if (wechat && (!has_cloud || online != g_live.online_gen || g_live.ai_io_stopping)) {
        if (has_cloud) s_cancel_pending = outgoing;
        live_lock_release();
        if (has_cloud && flush_voip_cancel() == XIAOTAI_ERR_BUSY) arm_drain_retry_owner();
        xiaotai_activity_end(act_id);
        return;
    }
    const uint64_t rtc_gen = wechat ? 0 : live_alloc_rtc_gen_locked(gen);
    s_outgoing = wechat ? outgoing : (voip_attempt_t){0};
    g_live.confirmed = false;
    g_live.voip_ref = (xiaotai_cloud_service_voip_ref){0};
    g_live.wechat = wechat;
    g_live.call_online = online;
    g_live.call_down = down;
    g_live.call_video_mode = mode;
    g_live.call_activity_id = act_id;
    g_live.call_rtc_gen = rtc_gen;
    g_live.snap.call = (xiaotai_ui_call_t){
        .generation = gen,
        .state = XIAOTAI_UI_CALL_DIALING,
        .incoming = 0U,
        .ringing = 0U,
        .video = video ? 1U : 0U,
        .previous_released = 1U,
    };
    live_copy_utf8(g_live.snap.call.peer, sizeof g_live.snap.call.peer, peer_name[0] ? peer_name : peer_id);
    memcpy(g_live.call_peer_id, peer_id, sizeof g_live.call_peer_id);
    live_copy_utf8(g_live.call_room, sizeof g_live.call_room, room);
    uint32_t timeout = g_live.config.ring_timeout_ms;
    g_live.answer_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
    live_publish_locked();
    live_lock_release();
    uint32_t tid;
    if (!has_cloud || !cops.rtc_start || (!wechat && !room[0]) ||
        xiaotai_timer_start(timeout, on_answer_timeout, (void *)(uintptr_t)gen, &tid)) {
        finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
        return;
    }
    live_lock_acquire();
    g_live.answer_timer_id = tid;
    live_lock_release();
    if (wechat) return;
    (void)recheck_draining_rtc_owner();
    if (cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, rtc_gen) == XIAOTAI_OK) {
        live_lock_acquire();
        clear_older_draining_locked(rtc_gen);
        live_lock_release();
    } else {
        finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
    }
}

static void start_dial_owner(uint64_t book_gen, uint16_t index, uint8_t action)
{
    start_dial_core_owner(book_gen, index, action, NULL);
}

static void execute_ai_handoff_target_owner(const live_ai_handoff_t *handoff)
{
    if (!handoff || handoff->kind == LIVE_AI_HANDOFF_NONE) return;
    if (!enter_operation()) return;

    if (handoff->kind == LIVE_AI_HANDOFF_DEVICE_CALL || handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL) {
        const bool wechat = handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL;
        const bool cancel_busy = wechat && flush_voip_cancel() == XIAOTAI_ERR_BUSY;
        if (cancel_busy) arm_drain_retry_owner();

        char peer_id[65] = {0};
        char peer_name[65] = {0};
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        uint64_t online = 0U;
        uint64_t gen = 0U;
        uint32_t timeout = 0U;
        bool use_caps = false;
        xiaotai_media_video_capabilities_t caps = {0};
        video_query_t query = NULL;
        bool ready = false;

        live_lock_acquire();
        if (!g_live.ai_io_stopping && g_live.cloud_online && g_live.online_gen == handoff->online_gen &&
            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
            !foreground_open_locked() && g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
            g_live.snap.contacts_generation != 0U && g_live.snap.contacts_generation == handoff->book_gen &&
            (!wechat ? (handoff->device_index < g_live.snap.device_count && g_live.cloud_ops.call_request != NULL)
                     : (g_live.cloud_ops.voip_call != NULL && g_live.cloud_ops.voip_cancel != NULL))) {
            online = g_live.online_gen;
            use_caps = live_media_ops()->get_video_capabilities != NULL;
            caps = g_live.caps;
            if (wechat) {
                live_copy_utf8(peer_name, sizeof peer_name, handoff->wechat_contact.name);
            } else {
                memcpy(peer_id, g_live.devices[handoff->device_index].id, sizeof peer_id);
                memcpy(peer_name, g_live.devices[handoff->device_index].name, sizeof peer_name);
            }
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
            gen = live_alloc_gen_locked();
            timeout = g_live.config.ring_timeout_ms;
            query = handoff->video ? live_media_ops()->get_preferred_video_mode : NULL;
            ready = true;
        }
        live_lock_release();

        if (!ready) {
            leave_operation();
            return;
        }
        if (cancel_busy) {
            publish_dial_failure(gen);
            leave_operation();
            return;
        }

        uint8_t up = 0U, down = 0U;
        if (handoff->video) live_video_pair(caps, true, &up, &down);
        const xiaotai_video_mode_t mode = use_caps ? up : preferred_video(query);
        const bool video = mode != XIAOTAI_VIDEO_OFF;
        const uint8_t dir = down ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV
                                 : video ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY : XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO;

        const xiaotai_activity_t call_act = {
            .name = "call",
            .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                         (video ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                         (down ? XIAOTAI_RESOURCE_SCREEN : 0U),
            .revoked = on_call_activity_revoked,
            .ctx = NULL,
            .generation = (uint32_t)gen,
        };
        uint32_t act_id = 0U;
        if (xiaotai_activity_begin(&call_act, &act_id) != XIAOTAI_OK) {
            publish_dial_failure(gen);
            leave_operation();
            return;
        }

        live_lock_acquire();
        if (g_live.ai_io_stopping || !g_live.cloud_online || g_live.online_gen != online ||
            foreground_open_locked() || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            live_lock_release();
            xiaotai_activity_end(act_id);
            leave_operation();
            return;
        }
        /* Write call state and deadline BEFORE starting the one-shot timer so
         * on_answer_timeout can never fire prematurely and drop the timeout. */
        s_outgoing = (voip_attempt_t){0};
        g_live.confirmed = false;
        g_live.voip_ref = (xiaotai_cloud_service_voip_ref){0};
        g_live.wechat = wechat;
        g_live.call_online = online;
        g_live.call_down = down;
        g_live.call_video_mode = mode;
        g_live.call_activity_id = act_id;
        g_live.call_rtc_gen = 0U;
        g_live.answer_timer_id = 0U;
        g_live.answer_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
        g_live.snap.call = (xiaotai_ui_call_t){
            .generation = gen,
            .state = XIAOTAI_UI_CALL_DIALING,
            .incoming = 0U,
            .ringing = 0U,
            .video = video ? 1U : 0U,
            .previous_released = 1U,
        };
        live_copy_utf8(g_live.snap.call.peer, sizeof g_live.snap.call.peer, peer_name[0] ? peer_name : peer_id);
        memcpy(g_live.call_peer_id, peer_id, sizeof g_live.call_peer_id);
        g_live.call_room[0] = '\0';
        g_live.ai_handoff_target_inflight = true;
        live_publish_locked();
        live_lock_release();

        uint32_t tid = 0U;
        if (xiaotai_timer_start(timeout, on_answer_timeout, (void *)(uintptr_t)gen, &tid) != XIAOTAI_OK) {
            live_lock_acquire();
            g_live.ai_handoff_target_inflight = false;
            live_lock_release();
            finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.snap.call.generation == gen && g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING) {
            g_live.answer_timer_id = tid;
            tid = 0U;
        }
        live_lock_release();
        if (tid != 0U) {
            xiaotai_timer_cancel(tid);
            leave_operation();
            return;
        }

        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_HANDOFF_DIAL,
            .biz_gen = gen,
            .rtc_gen = 0U,
            .online_gen = online,
            .wechat = wechat,
            .video = video,
            .dir = dir,
            .cs = cs,
            .cops = cops,
        };
        if (wechat) op.handoff.wechat_contact = handoff->wechat_contact;
        else memcpy(op.handoff.peer_id, peer_id, sizeof op.handoff.peer_id);

        const xiaotai_err_t qerr = enqueue_ai_io(&op);
        xiaotai_live_wipe(&op, sizeof op);
        if (qerr != XIAOTAI_OK) {
            live_lock_acquire();
            g_live.ai_handoff_target_inflight = false;
            live_lock_release();
            finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
        } else {
            arm_drain_retry_owner();
        }
        leave_operation();
        return;
    }

    if (handoff->kind == LIVE_AI_HANDOFF_ROOM_JOIN) {
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        uint64_t online = 0U;
        uint64_t gen = 0U;
        uint32_t timeout = 0U;
        bool ready = false;

        live_lock_acquire();
        if (!g_live.ai_io_stopping && g_live.cloud_online && g_live.online_gen == handoff->online_gen &&
            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
            g_live.cloud_ops.room_join != NULL && g_live.cloud_ops.room_assignment != NULL &&
            g_live.cloud_ops.room_connect != NULL && g_live.cloud_ops.rtc_start != NULL &&
            !foreground_open_locked() && g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE) {
            online = g_live.online_gen;
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
            gen = live_alloc_gen_locked();
            timeout = g_live.config.answer_timeout_ms < 10000U ? g_live.config.answer_timeout_ms : 10000U;
            ready = true;
        }
        live_lock_release();

        if (!ready) {
            leave_operation();
            return;
        }
        if (flush_pending_room_drain() == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            ++g_live.snap.last_failures;
            live_publish_locked();
            live_lock_release();
            arm_drain_retry_owner();
            room_log("drain", XIAOTAI_ERR_BUSY);
            leave_operation();
            return;
        }

        const xiaotai_activity_t room_act = {
            .name = "room",
            .resources = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK,
            .revoked = on_fg_activity_revoked,
            .ctx = NULL,
            .generation = (uint32_t)gen,
        };
        uint32_t act_id = 0U;
        if (xiaotai_activity_begin(&room_act, &act_id) != XIAOTAI_OK) {
            leave_operation();
            return;
        }

        char session_id[33];
        format_session_id(gen, session_id);
        uint64_t rtc_gen = 0U;
        live_lock_acquire();
        if (g_live.ai_io_stopping || !g_live.cloud_online || g_live.online_gen != online ||
            foreground_open_locked() || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            live_lock_release();
            xiaotai_activity_end(act_id);
            leave_operation();
            return;
        }
        /* Write room state and deadline BEFORE starting the one-shot timer. */
        rtc_gen = live_alloc_rtc_gen_locked(gen);
        g_live.fg_activity_id = act_id;
        g_live.fg_rtc_gen = rtc_gen;
        g_live.fg_rtc_started = false;
        g_live.fg_has_access = false;
        g_live.mic_request = 1U;
        g_live.room_timer_id = 0U;
        g_live.room_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
        g_live.snap.room.generation = gen;
        g_live.snap.room.state = XIAOTAI_UI_SESSION_CONNECTING;
        g_live.snap.room.elapsed_s = 0U;
        g_live.room_online = online;
        memcpy(g_live.room_session_id, session_id, sizeof g_live.room_session_id);
        live_copy_utf8(g_live.snap.room_code, sizeof g_live.snap.room_code, handoff->room_code);
        g_live.room_created_locally = false;
        xiaotai_live_wipe(g_live.room_local_password, sizeof g_live.room_local_password);
        g_live.ai_handoff_target_inflight = true;
        live_publish_locked();
        live_lock_release();

        uint32_t tid = 0U;
        if (xiaotai_timer_start(timeout, room_timeout, (void *)(uintptr_t)rtc_gen, &tid) != XIAOTAI_OK) {
            live_lock_acquire();
            g_live.ai_handoff_target_inflight = false;
            live_lock_release();
            fail_room_owner(rtc_gen, "timer", XIAOTAI_ERR_NO_MEM);
            leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.fg_rtc_gen == rtc_gen && g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING) {
            g_live.room_timer_id = tid;
            tid = 0U;
        }
        live_lock_release();
        if (tid != 0U) {
            xiaotai_timer_cancel(tid);
            leave_operation();
            return;
        }

        live_ai_io_op_t op = {
            .kind = LIVE_AI_IO_HANDOFF_ROOM,
            .biz_gen = gen,
            .rtc_gen = rtc_gen,
            .online_gen = online,
            .cs = cs,
            .cops = cops,
        };
        memcpy(op.handoff.room_code, handoff->room_code, sizeof op.handoff.room_code);
        memcpy(op.handoff.room_password, handoff->room_password, sizeof op.handoff.room_password);
        memcpy(op.handoff.room_session_id, session_id, sizeof op.handoff.room_session_id);

        const xiaotai_err_t qerr = enqueue_ai_io(&op);
        xiaotai_live_wipe(&op, sizeof op);
        if (qerr != XIAOTAI_OK) {
            live_lock_acquire();
            g_live.ai_handoff_target_inflight = false;
            live_lock_release();
            fail_room_owner(rtc_gen, "join", qerr);
        } else {
            arm_drain_retry_owner();
        }
        leave_operation();
        return;
    }

    leave_operation();
}

static void flush_pending_ai_handoff_target_owner(void)
{
    if (!enter_operation()) return;

    bool has_done = false;
    live_ai_handoff_kind_t kind = LIVE_AI_HANDOFF_NONE;
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    uint64_t online_gen = 0U;
    xiaotai_err_t err = XIAOTAI_OK;
    const char *stage = NULL;
    char call_room[64] = {0};
    xiaotai_cloud_service_room room = {0};
    xiaotai_cloud_service_access_ref access_ref = {0};

    live_lock_acquire();
    if (g_live.ai_handoff_target_done_pending) {
        has_done = true;
        kind = g_live.ai_handoff_target_kind;
        biz_gen = g_live.ai_handoff_target_biz_gen;
        rtc_gen = g_live.ai_handoff_target_rtc_gen;
        online_gen = g_live.ai_handoff_target_online_gen;
        err = g_live.ai_handoff_target_err;
        stage = g_live.ai_handoff_target_stage;
        memcpy(call_room, g_live.ai_handoff_target_call_room, sizeof call_room);
        room = g_live.ai_handoff_target_room;
        access_ref = g_live.ai_handoff_target_access_ref;
        clear_ai_handoff_target_locked();
        cancel_rtc_drain_timer_if_idle_locked();
    }
    live_lock_release();

    if (!has_done) {
        leave_operation();
        return;
    }

    if (kind == LIVE_AI_HANDOFF_WECHAT_CALL || kind == LIVE_AI_HANDOFF_DEVICE_CALL) {
        const bool wechat = kind == LIVE_AI_HANDOFF_WECHAT_CALL;
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        bool still_valid = false;
        bool release_stale_call = false;
        bool need_cancel_voip = false;
        bool need_cancel_device = false;
        uint64_t call_rtc = 0U;

        live_lock_acquire();
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        const bool same_call_open = !g_live.ai_io_stopping && g_live.snap.call.generation == biz_gen &&
                                    g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE;
        const bool same_wx_live = wechat && same_call_open && g_live.wechat && !g_live.snap.call.incoming &&
                                  g_live.cloud_online && g_live.online_gen == online_gen &&
                                  g_live.has_cloud_ops && cs != NULL &&
                                  (g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING ||
                                   g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING ||
                                   g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING ||
                                   g_live.snap.call.state == XIAOTAI_UI_CALL_TALKING);
        still_valid = wechat ? same_wx_live
                             : (same_call_open && g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                                g_live.cloud_online && g_live.online_gen == online_gen &&
                                g_live.has_cloud_ops && cs != NULL);
        if (!still_valid) {
            /* If the call is still holding its pre-acquired ③ lease (e.g. offline or
             * online_gen changed while dial was in-flight), release it cleanly! */
            release_stale_call = same_call_open;
            const bool peer_ended = g_live.snap.call.generation == biz_gen &&
                                    g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
                                    (g_live.snap.call.end_reason == XIAOTAI_UI_PEER_CANCEL ||
                                     g_live.snap.call.end_reason == XIAOTAI_UI_PEER_REJECT ||
                                     g_live.snap.call.end_reason == XIAOTAI_UI_PEER_HANGUP);
            if (wechat && err == XIAOTAI_OK && !peer_ended && g_live.has_cloud_ops && cs && cops.voip_cancel) {
                s_cancel_pending = (voip_attempt_t){cs, cops.voip_cancel, biz_gen};
                need_cancel_voip = true;
            } else if (!wechat && err == XIAOTAI_OK && call_room[0] != '\0' &&
                       g_live.has_cloud_ops && cs && cops.call_cancel) {
                need_cancel_device = true;
            }
        } else if (err == XIAOTAI_OK) {
            if (wechat) {
                s_outgoing = (voip_attempt_t){cs, cops.voip_cancel, biz_gen};
            } else if (call_room[0] && cops.rtc_start) {
                call_rtc = live_alloc_rtc_gen_locked(biz_gen);
                g_live.call_rtc_gen = call_rtc;
                live_copy_utf8(g_live.call_room, sizeof g_live.call_room, call_room);
                live_publish_locked();
            } else {
                err = XIAOTAI_ERR_INVALID_RESPONSE;
            }
        }
        live_lock_release();

        if (!still_valid) {
            if (release_stale_call) {
                finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
            }
            if (need_cancel_voip && flush_voip_cancel() == XIAOTAI_ERR_BUSY) {
                arm_drain_retry_owner();
            }
            if (need_cancel_device) {
                live_ai_io_op_t cop = {
                    .kind = LIVE_AI_IO_CALL_CANCEL,
                    .biz_gen = biz_gen,
                    .cs = cs,
                    .cops = cops,
                };
                live_copy_utf8(cop.handoff.call_room, sizeof cop.handoff.call_room, call_room);
                if (enqueue_ai_io(&cop) != XIAOTAI_OK) {
                    (void)cops.call_cancel(cs, call_room);
                }
            }
            leave_operation();
            return;
        }
        if (err != XIAOTAI_OK) {
            finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
            leave_operation();
            return;
        }
        if (!wechat && call_rtc != 0U) {
            (void)recheck_draining_rtc_owner();
            if (cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_LISTEN, call_rtc) == XIAOTAI_OK) {
                live_lock_acquire();
                clear_older_draining_locked(call_rtc);
                live_lock_release();
            } else {
                finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
            }
        }
        leave_operation();
        return;
    }

    if (kind == LIVE_AI_HANDOFF_ROOM_JOIN) {
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        bool still_valid = false;
        bool release_stale_room = false;
        bool version_ok = false;

        live_lock_acquire();
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        const bool same_room_open = !g_live.ai_io_stopping &&
                                    g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                    g_live.snap.room.generation == biz_gen &&
                                    g_live.fg_rtc_gen == rtc_gen;
        still_valid = same_room_open && g_live.cloud_online && g_live.online_gen == online_gen &&
                      g_live.has_cloud_ops && cs != NULL && cops.rtc_start != NULL;
        if (!still_valid) {
            release_stale_room = same_room_open;
        } else if (err == XIAOTAI_OK) {
            version_ok = room.version >= g_live.assignment_version;
            if (version_ok) {
                g_live.active_room = room;
                g_live.assignment_version = room.version;
                live_copy_utf8(g_live.snap.room_code, sizeof g_live.snap.room_code, room.code);
                g_live.fg_access_ref = access_ref;
                g_live.fg_has_access = true;
                g_live.fg_rtc_started = true;
                live_publish_locked();
            }
        }
        live_lock_release();

        if (!still_valid) {
            if (release_stale_room) {
                fail_room_owner(rtc_gen, stage ? stage : "offline",
                                err != XIAOTAI_OK ? err : XIAOTAI_ERR_INVALID_STATE);
            }
            leave_operation();
            return;
        }
        if (err != XIAOTAI_OK || !version_ok) {
            fail_room_owner(rtc_gen, stage ? stage : "join", err != XIAOTAI_OK ? err : XIAOTAI_ERR_INVALID_STATE);
            leave_operation();
            return;
        }
        (void)recheck_draining_rtc_owner();
        const xiaotai_err_t cerr = cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
        room_log("rtc", cerr);
        if (cerr != XIAOTAI_OK) {
            fail_room_owner(rtc_gen, "rtc", cerr);
        } else {
            live_lock_acquire();
            clear_older_draining_locked(rtc_gen);
            live_lock_release();
        }
        leave_operation();
        return;
    }

    leave_operation();
}

static void flush_pending_ai_handoff_owner(void)
{
    if (!enter_operation()) return;

    bool has_done = false;
    bool restore_active = false;
    bool run_target = false;
    uint64_t old_rtc_gen = 0U;
    live_ai_handoff_t handoff = {0};

    live_lock_acquire();
    if (g_live.ai_handoff_done_pending) {
        g_live.ai_handoff_done_pending = false;
        const bool reply_failed = g_live.ai_handoff_reply_failed;
        g_live.ai_handoff_reply_failed = false;
        const bool ending_match = !g_live.ai_io_stopping &&
                                  g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING &&
                                  g_live.fg_rtc_gen != 0U &&
                                  (!g_live.ai_handoff_pending ||
                                   (g_live.snap.ai.generation == g_live.ai_handoff.biz_gen &&
                                    g_live.fg_rtc_gen == g_live.ai_handoff.rtc_gen));
        if (ending_match) {
            has_done = true;
            const bool cancelled = !g_live.ai_handoff_pending ||
                                   (g_live.ai_handoff_cancel_biz_gen != 0U &&
                                    g_live.ai_handoff_cancel_biz_gen == g_live.snap.ai.generation) ||
                                   g_live.ai_handoff.kind == LIVE_AI_HANDOFF_NONE;
            const bool remote_ended = g_live.ai_handoff_remote_ended ||
                                      (g_live.ai_handoff_remote_end_rtc_gen != 0U &&
                                       g_live.ai_handoff_remote_end_rtc_gen == g_live.fg_rtc_gen);
            const bool link_alive = !cancelled && !remote_ended &&
                                    g_live.cloud_online &&
                                    g_live.online_gen == g_live.ai_handoff.online_gen;
            if (reply_failed && link_alive) {
                restore_active = true;
                g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
                clear_ai_handoff_locked();
                cancel_rtc_drain_timer_if_idle_locked();
                live_publish_locked();
            } else {
                /* Either reply succeeded, OR AI_STOP/preemption cancelled, OR remote
                 * already ended/closed or went offline during ENDING: ALWAYS tear down
                 * AI to IDLE cleanly and NEVER bounce a dead session back to ACTIVE! */
                handoff = g_live.ai_handoff;
                old_rtc_gen = g_live.fg_rtc_gen;
                run_target = !reply_failed && link_alive;
                g_live.fg_rtc_gen = 0U;
                g_live.fg_rtc_started = false;
                g_live.fg_has_access = false;
                g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
                g_live.snap.ai.elapsed_s = 0U;
                g_live.ai_start_us = 0;
                clear_ai_protocol_locked();
                clear_ai_handoff_locked();
                /* Release the higher-priority "ai" lease (rank 5) BEFORE
                 * entering "room" (rank 4) or "call" (rank 10). */
                end_fg_activity_locked();
                cancel_rtc_drain_timer_if_idle_locked();
                live_publish_locked();
            }
        } else {
            clear_ai_handoff_locked();
            cancel_rtc_drain_timer_if_idle_locked();
        }
    }
    live_lock_release();

    if (!has_done || restore_active) {
        xiaotai_live_wipe(&handoff, sizeof handoff);
        leave_operation();
        return;
    }

    if (old_rtc_gen != 0U) {
        (void)stop_pump_if_running(old_rtc_gen);
        (void)stop_media_for_gen(old_rtc_gen);
        const xiaotai_err_t rtc_err = stop_cloud_rtc(old_rtc_gen);
        if (rtc_err == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            if (!g_live.ai_io_stopping) {
                g_live.draining_rtc_gen = old_rtc_gen;
                if (run_target && g_live.cloud_online && g_live.online_gen == handoff.online_gen &&
                    !g_live.handover_pending && g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE) {
                    g_live.ai_handoff = handoff;
                    g_live.ai_handoff_wait_drain = true;
                }
            }
            live_lock_release();
            arm_drain_retry_owner();
            xiaotai_live_wipe(&handoff, sizeof handoff);
            leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.draining_rtc_gen == old_rtc_gen) {
            g_live.draining_rtc_gen = 0U;
            cancel_rtc_drain_timer_if_idle_locked();
        }
        if (g_live.ai_cancel_drain_rtc_gen == old_rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
        live_lock_release();
        if (rtc_err != XIAOTAI_OK && rtc_err != XIAOTAI_ERR_INVALID_STATE) {
            xiaotai_live_wipe(&handoff, sizeof handoff);
            leave_operation();
            return;
        }
    }

    if (run_target) {
        execute_ai_handoff_target_owner(&handoff);
    }
    xiaotai_live_wipe(&handoff, sizeof handoff);
    leave_operation();
}

/* ------------------------------------------- owner dispatch & events */

/* Priority table aligned with ③ arbitration: call=10 > ai=5 > room=4 > view=3. */
static uint8_t view_preempt_priority(uint8_t action)
{
    switch (action) {
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        return 10U;
    case XIAOTAI_UI_AI_START:
        return 5U;
    case XIAOTAI_UI_ROOM_JOIN:
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
        return 4U;
    default:
        return 0U;
    }
}

static bool try_preempt_view_owner(const xiaotai_ui_request_t *req, bool external)
{
    const uint8_t prio = req ? view_preempt_priority(req->action) : 0U;
    if (prio == 0U) return false;

    const bool is_dial = prio == 10U;
    const bool wechat = req->action == XIAOTAI_UI_WECHAT_AUDIO_DIAL || req->action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;

    live_lock_acquire();
    const bool view_open = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE ||
                           g_live.view_closing || g_live.view_waiting_drain;
    const bool non_view_busy = g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
                               g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
                               (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
                                g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING);
    if (!view_open || non_view_busy || g_live.ai_io_stopping || g_live.system_resetting) {
        live_lock_release();
        return false;
    }
    if (is_dial) {
        if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE ||
            g_live.snap.contacts_generation == 0U ||
            req->generation != g_live.snap.contacts_generation ||
            (!wechat && req->value >= g_live.snap.device_count)) {
            live_lock_release();
            return false;
        }
        if (wechat && !g_live.has_wechat) {
            g_live.guide = g_live.caps.screen_width ? XIAOTAI_UI_WECHAT_SHOW_MINI_PROGRAM
                                                    : XIAOTAI_UI_WECHAT_PROMPT_SCAN_DEVICE;
            live_publish_locked();
            live_lock_release();
            return true;
        }
    }
    if (g_live.view_answer_handover_gen == 0U) {
        if (!g_live.view_preempt_pending || prio >= view_preempt_priority(g_live.view_preempt_req.action)) {
            g_live.view_preempt_pending = true;
            g_live.view_preempt_req = *req;
            g_live.view_preempt_external = external;
        }
    }
    live_lock_release();
    begin_view_teardown_owner();
    return true;
}

static void live_session_dispatch_request_impl(const xiaotai_ui_request_t *req, bool external)
{
    if (req && req->action == XIAOTAI_UI_AI_STOP) {
        live_lock_acquire();
        if (g_live.ai_handoff_pending && g_live.ai_handoff.biz_gen == req->generation) {
            g_live.ai_handoff_cancel_biz_gen = req->generation;
            g_live.ai_handoff.kind = LIVE_AI_HANDOFF_NONE;
            xiaotai_live_wipe(g_live.ai_handoff.room_password, sizeof g_live.ai_handoff.room_password);
        }
        live_lock_release();
    }
    flush_pending_ai_fail_owner();
    flush_pending_ai_handoff_owner();
    flush_pending_ai_handoff_target_owner();
    flush_pending_view_io_owner();
    if (!req) return;
    /* Recheck origin gate on owner dispatch (defense in depth). */
    if (external && (req->action == XIAOTAI_UI_BIND_CONFIRM ||
                     req->action == XIAOTAI_UI_BIND_RETRY ||
                     req->action == XIAOTAI_UI_BIND_CANCEL ||
                     req->action == XIAOTAI_UI_REPROVISION ||
                     req->action == XIAOTAI_UI_FACTORY_RESET)) {
        return;
    }

    switch (req->action) {
    case XIAOTAI_UI_AI_START: {
        live_lock_acquire();
        const bool resetting = g_live.system_resetting;
        if (g_live.ai_handoff_wait_drain) clear_ai_handoff_locked();
        live_lock_release();
        if (!resetting && !try_preempt_view_owner(req, external)) start_ai_owner();
        break;
    }
    case XIAOTAI_UI_AI_SUBMIT: {
        uint64_t biz_gen = 0U;
        uint64_t rtc_gen = 0U;
        bool ready = false;
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        live_lock_acquire();
        if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
            g_live.snap.ai.generation == req->generation &&
            g_live.ai_handshake_acked) {
            biz_gen = g_live.snap.ai.generation;
            rtc_gen = g_live.fg_rtc_gen;
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
            ready = true;
        }
        live_lock_release();
        if (!ready) {
            live_diag_count_stale();
            break;
        }
        if (rtc_gen != 0U && cs && cops.rtc_send_command) {
            live_ai_io_op_t op = {
                .kind = LIVE_AI_IO_SEND_CMD,
                .biz_gen = biz_gen,
                .rtc_gen = rtc_gen,
                .word = XIAOTAI_AI_WIRE_COMMAND,
                .payload_len = sizeof(XIAOTAI_AI_WIRE_SUBMIT) - 1U,
                .cs = cs,
                .cops = cops,
            };
            memcpy(op.payload, XIAOTAI_AI_WIRE_SUBMIT, op.payload_len);
            const xiaotai_err_t qerr = enqueue_ai_io(&op);
            if (qerr != XIAOTAI_OK) {
                XIAOTAI_LOGW(LIVE_TAG, "ai submit_speech enqueue failed: gen=%llu err=%d",
                             (unsigned long long)biz_gen, (int)qerr);
            }
        }
        break;
    }
    case XIAOTAI_UI_AI_STOP: {
        bool match = false;
        bool send_end = false;
        uint64_t biz_gen = 0U;
        uint64_t rtc_gen = 0U;
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        live_lock_acquire();
        if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE && g_live.snap.ai.generation == req->generation) {
            match = true;
            biz_gen = g_live.snap.ai.generation;
            rtc_gen = g_live.fg_rtc_gen;
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
            send_end = g_live.ai_handshake_acked && rtc_gen != 0U && g_live.has_cloud_ops && cs != NULL &&
                       cops.rtc_send_command != NULL;
            if (send_end) {
                g_live.fg_rtc_gen = 0U;
                g_live.fg_rtc_started = false;
                g_live.snap.ai.state = XIAOTAI_UI_SESSION_IDLE;
                g_live.snap.ai.elapsed_s = 0U;
                g_live.ai_start_us = 0;
                g_live.fg_has_access = false;
                clear_ai_protocol_locked();
                clear_ai_handoff_locked();
                end_fg_activity_locked();
                live_publish_locked();
            } else {
                clear_ai_handoff_locked();
                end_fg_activity_locked();
            }
        }
        live_lock_release();
        if (!match) {
            live_diag_count_stale();
            break;
        }
        XIAOTAI_LOGI(LIVE_TAG, "ai stop: gen=%llu rtc_gen=%llu", (unsigned long long)biz_gen,
                     (unsigned long long)rtc_gen);
        if (send_end) {
            (void)stop_pump_if_running(rtc_gen);
            (void)stop_media_for_gen(rtc_gen);
            live_ai_io_op_t op = {
                .kind = LIVE_AI_IO_END_AND_STOP,
                .biz_gen = biz_gen,
                .rtc_gen = rtc_gen,
                .word = XIAOTAI_AI_WIRE_COMMAND,
                .payload_len = sizeof(XIAOTAI_AI_WIRE_END_SESSION) - 1U,
                .cs = cs,
                .cops = cops,
            };
            memcpy(op.payload, XIAOTAI_AI_WIRE_END_SESSION, op.payload_len);
            if (enqueue_ai_io(&op) != XIAOTAI_OK) {
                live_lock_acquire();
                if (rtc_gen != 0U && g_live.ai_io_running) {
                    g_live.ai_cancel_drain_rtc_gen = rtc_gen;
                }
                live_lock_release();
                const xiaotai_err_t rtc_err = stop_cloud_rtc(rtc_gen);
                live_lock_acquire();
                if (rtc_err == XIAOTAI_ERR_BUSY) {
                    g_live.draining_rtc_gen = rtc_gen;
                } else {
                    if (g_live.draining_rtc_gen == rtc_gen) {
                        g_live.draining_rtc_gen = 0U;
                        cancel_rtc_drain_timer_if_idle_locked();
                    }
                    if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
                }
                live_lock_release();
                if (rtc_err == XIAOTAI_ERR_BUSY) {
                    arm_rtc_drain_retry_owner(rtc_gen);
                }
            }
        } else {
            teardown_fg_activity_owner();
        }
        break;
    }
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        live_lock_acquire();
        if (g_live.ai_handoff_wait_drain) clear_ai_handoff_locked();
        live_lock_release();
        if (!try_preempt_view_owner(req, external)) start_dial_owner(req->generation, req->value, req->action);
        break;
    case XIAOTAI_UI_ROOM_SYNC:
        sync_assignment(0);
        break;
    case XIAOTAI_UI_ROOM_JOIN:
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
        live_lock_acquire();
        if (g_live.ai_handoff_wait_drain) clear_ai_handoff_locked();
        live_lock_release();
        if (!try_preempt_view_owner(req, external)) {
            start_room_owner(req->action == XIAOTAI_UI_ROOM_JOIN_INVITE ? &req->invite : NULL,
                             req->action == XIAOTAI_UI_ROOM_JOIN);
        }
        break;
    case XIAOTAI_UI_ANSWER:
        start_answer_owner(req->generation);
        break;
    case XIAOTAI_UI_REJECT: {
        char room[64] = {0};
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        bool match = false;
        live_lock_acquire();
        if (g_live.snap.call.state == XIAOTAI_UI_CALL_RINGING && g_live.snap.call.generation == req->generation) {
            match = true;
            memcpy(room, g_live.call_room, sizeof room);
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
        }
        live_lock_release();
        if (!match) {
            live_diag_count_stale();
            break;
        }
        if (cs && cops.call_reject && room[0]) (void)cops.call_reject(cs, room);
        /* Rejecting a RINGING call leaves any existing activity untouched. */
        finish_call_owner(req->generation, XIAOTAI_UI_LOCAL_REJECT, false);
        break;
    }
    case XIAOTAI_UI_HANGUP: {
        char room[64] = {0};
        bool dialing = false;
        bool match = false;
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        live_lock_acquire();
        if (g_live.snap.call.generation == req->generation &&
            g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
            g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING) {
            match = true;
            dialing = g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING;
            memcpy(room, g_live.call_room, sizeof room);
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
        }
        live_lock_release();
        if (!match) {
            live_diag_count_stale();
            break;
        }
        if (cs && room[0]) {
            if (dialing && cops.call_cancel) (void)cops.call_cancel(cs, room);
            else if (!dialing && cops.call_hangup) (void)cops.call_hangup(cs, room);
        }
        finish_call_owner(req->generation, XIAOTAI_UI_LOCAL_HANGUP, true);
        break;
    }

    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN: {
        const bool talk = req->action == XIAOTAI_UI_ROOM_TALK;
        bool match = false;
        uint64_t rtc_gen = 0U;
        const xiaotai_live_media_ops_t *mops = NULL;
        live_lock_acquire();
        if (!g_live.leaving && g_live.snap.room.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.snap.room.generation == req->generation) {
            match = true;
            rtc_gen = g_live.fg_rtc_gen;
            g_live.snap.ptt = talk ? 1U : 0U;
            mops = live_media_ops();
            live_publish_locked();
        }
        live_lock_release();
        if (match && rtc_gen && mops && mops->set_capture) {
            xiaotai_media_status_t status = mops->set_capture(rtc_gen, talk);
            if (status != XIAOTAI_MEDIA_OK) fail_room_owner(rtc_gen, "capture", status);
            else room_command(rtc_gen, false, talk);
        } else if (match) fail_room_owner(rtc_gen, "capture", XIAOTAI_ERR_NOT_SUPPORTED);
        else live_diag_count_stale();
        break;
    }
    case XIAOTAI_UI_ROOM_LEAVE: {
        live_lock_acquire();
        if (g_live.leaving || g_live.snap.room.state == XIAOTAI_UI_SESSION_IDLE ||
            g_live.snap.room.generation != req->generation) {
            live_lock_release();
            live_diag_count_stale();
            break;
        }
        if (g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING) {
            end_fg_activity_locked();
            live_lock_release();
            teardown_fg_activity_owner();
            break;
        }
        /* Close the uplink now. Send the notification on the same worker
         * as PTT and bound the wait even if the completion cannot be queued. */
        g_live.leaving = true;
        g_live.snap.ptt = 0;
        const xiaotai_live_media_ops_t *mops = live_media_ops();
        live_ai_io_op_t op = {.kind = LIVE_ROOM_LEAVE, .biz_gen = req->generation, .rtc_gen = g_live.fg_rtc_gen,
                              .cs = g_live.cloud_session, .cops = g_live.cloud_ops, .word = ROOM_COMMAND};
        live_publish_locked();
        live_lock_release();
        if (mops->set_capture) (void)mops->set_capture(op.rtc_gen, false);
        void *ctx = (void *)(uintptr_t)op.rtc_gen;
        uint32_t tid;
        if (xiaotai_timer_start(500, room_left, ctx, &tid)) {
            room_left(ctx);
            break;
        }
        live_lock_acquire();
        g_live.room_timer_id = tid;
        live_lock_release();
        if (enqueue_ai_io(&op)) room_left(ctx);
        break;
    }
    case XIAOTAI_UI_VIEW_OPEN: {
        live_lock_acquire();
        const bool view_resetting = g_live.system_resetting;
        live_lock_release();
        if (!view_resetting) start_view_owner();
        break;
    }
    case XIAOTAI_UI_VIEW_CLOSE: {
        bool match = false;
        live_lock_acquire();
        if (g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE &&
            g_live.snap.view.generation == req->generation &&
            !g_live.view_closing && !g_live.view_waiting_drain) {
            match = true;
        }
        live_lock_release();
        if (match) begin_view_teardown_owner();
        else live_diag_count_stale();
        break;
    }
    case XIAOTAI_UI_SET_OUTPUT: {
        const unsigned pct = req->value > 100U ? 100U : req->value;
        const bool muted = req->muted != 0U;
        const xiaotai_live_media_ops_t *mops = live_media_ops();
        if (mops->set_output) (void)mops->set_output(pct, muted);
        live_lock_acquire();
        g_live.snap.volume_percent = (uint8_t)pct;
        g_live.snap.muted = muted ? 1U : 0U;
        live_publish_locked();
        live_lock_release();
        break;
    }
    case XIAOTAI_UI_BIND_CONFIRM:
    case XIAOTAI_UI_BIND_RETRY:
    case XIAOTAI_UI_BIND_CANCEL: {
        xiaotai_live_bind_hooks_t hooks = {0};
        live_lock_acquire();
        hooks = g_live.bind_hooks;
        live_lock_release();
        if (hooks.on_action) {
            (void)hooks.on_action((xiaotai_ui_action_t)req->action, req->generation, external, hooks.ctx);
        }
        break;
    }
    case XIAOTAI_UI_REPROVISION: {
        xiaotai_err_t (*fn)(void *ctx) = NULL;
        void *ctx = NULL;
        bool has_fg = false;
        bool has_view = false;
        live_lock_acquire();
        if (!g_live.system_resetting && !g_live.reprovision_in_progress && !g_live.ai_io_stopping &&
            g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE && g_live.system_hooks.reprovision != NULL) {
            fn = g_live.system_hooks.reprovision;
            ctx = g_live.system_hooks.ctx;
            g_live.reprovision_in_progress = true;
            g_live.view_preempt_pending = false;
            clear_ai_handoff_locked();
            has_view = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE &&
                       !g_live.view_closing && !g_live.view_waiting_drain;
            has_fg = !has_view && (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
                                   g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
                                   g_live.fg_activity_id != 0U);
            if (has_fg) end_fg_activity_locked();
            live_publish_locked();
        }
        live_lock_release();
        if (!fn) {
            live_diag_count_stale();
            break;
        }
        if (has_fg) (void)teardown_fg_activity_owner();
        if (has_view) begin_view_teardown_owner();
        const xiaotai_err_t rerr = fn(ctx);
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "reprovision failed: err=%d", (int)rerr);
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "reprovision triggered");
        }
        live_lock_acquire();
        if (!g_live.ai_io_stopping) {
            g_live.reprovision_in_progress = false;
            if (rerr != XIAOTAI_OK) ++g_live.snap.last_failures;
            live_publish_locked();
        }
        live_lock_release();
        break;
    }
    case XIAOTAI_UI_FACTORY_RESET: {
        xiaotai_err_t (*fn)(void *ctx) = NULL;
        void *ctx = NULL;
        uint8_t call_state = XIAOTAI_UI_CALL_IDLE;
        uint64_t call_gen = 0U;
        bool has_fg = false;
        bool has_view = false;
        live_lock_acquire();
        if (!g_live.system_resetting && !g_live.ai_io_stopping && g_live.system_hooks.factory_reset != NULL) {
            fn = g_live.system_hooks.factory_reset;
            ctx = g_live.system_hooks.ctx;
            g_live.system_resetting = true;
            g_live.view_preempt_pending = false;
            g_live.view_answer_handover_gen = 0U;
            clear_ai_handoff_locked();
            call_state = g_live.snap.call.state;
            call_gen = g_live.snap.call.generation;
            has_view = g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE &&
                       !g_live.view_closing && !g_live.view_waiting_drain;
            has_fg = !has_view && (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE ||
                                   g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE ||
                                   g_live.fg_activity_id != 0U);
            if (has_fg) end_fg_activity_locked();
            live_publish_locked();
        }
        live_lock_release();
        if (!fn) {
            live_diag_count_stale();
            break;
        }
        if (call_state != XIAOTAI_UI_CALL_IDLE) {
            finish_call_owner(call_gen,
                              call_state == XIAOTAI_UI_CALL_RINGING ? XIAOTAI_UI_LOCAL_REJECT
                                                                    : XIAOTAI_UI_LOCAL_HANGUP,
                              call_state != XIAOTAI_UI_CALL_RINGING);
        }
        if (has_fg) (void)teardown_fg_activity_owner();
        if (has_view) begin_view_teardown_owner();
        const xiaotai_err_t ferr = fn(ctx);
        if (ferr != XIAOTAI_OK) {
            XIAOTAI_LOGE(LIVE_TAG, "factory reset trigger failed: err=%d", (int)ferr);
            live_lock_acquire();
            if (!g_live.ai_io_stopping) {
                g_live.system_resetting = false;
                ++g_live.snap.last_failures;
                live_publish_locked();
            }
            live_lock_release();
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "factory reset triggered");
        }
        break;
    }
    }
}

void live_session_dispatch_request(const xiaotai_ui_request_t *req, bool external)
{
    /* View startup owns its own outer admission check and rejects nesting. */
    if (req && req->action == XIAOTAI_UI_VIEW_OPEN) {
        live_session_dispatch_request_impl(req, external);
        return;
    }
    if (!enter_operation()) return;
    live_session_dispatch_request_impl(req, external);
    leave_operation();
}

static void live_session_on_call_signal_impl(const xiaotai_cloud_service_call_signal *sig)
{
    flush_pending_view_io_owner();
    if (!sig) return;

    live_lock_acquire();
    if (!g_live.registered || g_live.online_gen == 0U || sig->online_generation != g_live.online_gen) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }

    if (g_live.wechat && sig->kind != XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) {
        live_lock_release();
        return;
    }
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) {
        if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            /* Deduplicate repeated notices for the same room + caller. */
            if (strcmp(g_live.call_room, sig->room_id) == 0 && strcmp(g_live.call_peer_id, sig->caller_id) == 0) {
                live_lock_release();
                live_diag_count_dup_ring();
                return;
            }
            /* Second distinct incoming call: auto BUSY_REJECT, keep primary untouched! */
            ++g_live.snap.call.busy_rejects;
            g_live.snap.call.second_reason = XIAOTAI_UI_BUSY_REJECT;
            xiaotai_cloud_service_session *cs = g_live.cloud_session;
            xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
            live_publish_locked();
            live_lock_release();
            if (cs && cops.call_reject && sig->room_id[0]) {
                (void)cops.call_reject(cs, sig->room_id);
            }
            return;
        }

        /* Fresh incoming call while call state is IDLE. Arm the ring timeout
         * timer FIRST; never enter RINGING without an active deadline timer. */
        const uint64_t gen = live_alloc_gen_locked();
        const uint32_t ring_ms = g_live.config.ring_timeout_ms;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        live_lock_release();

        const int64_t ring_deadline = xiaotai_time_us() + (int64_t)ring_ms * 1000;
        uint32_t tid = 0U;
        if (xiaotai_timer_start(ring_ms, on_ring_timeout, (void *)(uintptr_t)gen, &tid) != XIAOTAI_OK) {
            if (cs && cops.call_reject && sig->room_id[0]) {
                (void)cops.call_reject(cs, sig->room_id);
            }
            return;
        }

        live_lock_acquire();
        if (!g_live.registered || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
            live_lock_release();
            xiaotai_timer_cancel(tid);
            return;
        }
        g_live.ring_timer_id = tid;
        g_live.ring_deadline_us = ring_deadline;
        g_live.call_rtc_gen = 0U;
        g_live.snap.call = (xiaotai_ui_call_t){
            .generation = gen,
            .talking_s = 0U,
            .busy_rejects = 0U,
            .state = XIAOTAI_UI_CALL_RINGING,
            .end_reason = XIAOTAI_UI_REASON_NONE,
            .second_reason = XIAOTAI_UI_REASON_NONE,
            .incoming = 1U,
            .ringing = 1U,
            .video = sig->video,
            .previous_released = 0U,
            .cloud_connected = 0U,
            .media_ready = 0U,
        };
        live_copy_utf8(g_live.call_room, sizeof g_live.call_room, sig->room_id);
        live_copy_utf8(g_live.call_peer_id, sizeof g_live.call_peer_id, sig->caller_id);
        resolve_peer_name_locked(sig->caller_id, g_live.snap.call.peer);
        live_publish_locked();
        live_lock_release();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED) {
        bool match = g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING && !g_live.peer_answered &&
                     sig->room_id[0] && !strcmp(g_live.call_room, sig->room_id);
        uint64_t gen = g_live.snap.call.generation;
        live_lock_release();
        if (match) device_answer_owner(gen);
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_CANCEL) {
        const bool match = g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
                           g_live.snap.call.incoming == 1U &&
                           strcmp(g_live.call_room, sig->room_id) == 0;
        const uint64_t gen = g_live.snap.call.generation;
        const bool needs_teardown = g_live.snap.call.state != XIAOTAI_UI_CALL_RINGING;
        live_lock_release();
        if (match) finish_call_owner(gen, XIAOTAI_UI_PEER_CANCEL, needs_teardown);
        else live_diag_count_stale();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_REJECT) {
        const bool match = g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                           strcmp(g_live.call_room, sig->room_id) == 0;
        const uint64_t gen = g_live.snap.call.generation;
        live_lock_release();
        if (match) finish_call_owner(gen, XIAOTAI_UI_PEER_REJECT, true);
        else live_diag_count_stale();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL) {
        const bool match = g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE &&
                           strcmp(g_live.active_room.id, sig->room_id) == 0;
        if (match) end_fg_activity_locked();
        live_lock_release();
        if (match) teardown_fg_activity_owner();
        else live_diag_count_stale();
        return;
    }

    live_lock_release();
}

void live_session_on_call_signal(const xiaotai_cloud_service_call_signal *sig)
{
    if (!enter_operation()) return;
    live_session_on_call_signal_impl(sig);
    leave_operation();
}

static void live_session_on_rtc_event_impl(const xiaotai_cloud_service_rtc_event *ev)
{
    if (ev && ev->generation != 0U &&
        (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED)) {
        live_lock_acquire();
        if (g_live.fg_rtc_gen == ev->generation &&
            (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING || g_live.ai_handoff_pending)) {
            g_live.ai_handoff_remote_ended = true;
            g_live.ai_handoff_remote_end_rtc_gen = ev->generation;
        }
        live_lock_release();
    }
    flush_pending_ai_fail_owner();
    flush_pending_ai_handoff_owner();
    flush_pending_ai_handoff_target_owner();
    flush_pending_view_io_owner();
    if (!ev || ev->generation == 0U) {
        live_diag_count_stale();
        return;
    }

    live_lock_acquire();
    /* P0-1: Handle completion of an asynchronous old RTC drain (CLOSED). */
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED &&
        ((g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen == ev->generation) ||
         (g_live.view_waiting_drain && g_live.fg_rtc_gen == ev->generation))) {
        const bool finish_view = g_live.view_waiting_drain && g_live.fg_rtc_gen == ev->generation;
        const bool answer_priority = !finish_view &&
                                     g_live.handover_pending &&
                                     !g_live.handover_defer &&
                                     g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
                                     g_live.handover_gen == g_live.snap.call.generation;
        if (answer_priority && g_live.ai_handoff_wait_drain) {
            clear_ai_handoff_locked();
        }
        const bool wait_ai_handoff = !finish_view && !answer_priority && !g_live.ai_io_stopping &&
                                     g_live.ai_handoff_wait_drain &&
                                     g_live.ai_handoff.rtc_gen == ev->generation;
        if (!finish_view && !wait_ai_handoff) {
            g_live.draining_rtc_gen = 0U;
            cancel_rtc_drain_timer_if_idle_locked();
        }
        const uint64_t hgen = g_live.handover_gen;
        const xiaotai_err_t hres = (ev->result == XIAOTAI_OK) ? XIAOTAI_OK : ev->result;
        live_lock_release();
        if (finish_view) {
            /* Confirm backend slot is actually free before replaying any pending
             * higher-priority preemptor; if still transiently BUSY, keep waiting
             * on the bounded 80ms drain retry timer instead of dropping handover. */
            const xiaotai_err_t probe = stop_cloud_rtc(ev->generation);
            if (probe == XIAOTAI_ERR_BUSY) {
                live_lock_acquire();
                if (!g_live.ai_io_stopping && g_live.view_waiting_drain && g_live.fg_rtc_gen == ev->generation) {
                    g_live.draining_rtc_gen = ev->generation;
                }
                live_lock_release();
                arm_drain_retry_owner();
                return;
            }
            complete_view_drain_owner(ev->generation, hres);
        } else if (wait_ai_handoff) {
            const xiaotai_err_t probe = stop_cloud_rtc(ev->generation);
            if (probe == XIAOTAI_ERR_BUSY) {
                live_lock_acquire();
                if (!g_live.ai_io_stopping && g_live.ai_handoff_wait_drain &&
                    g_live.ai_handoff.rtc_gen == ev->generation) {
                    g_live.draining_rtc_gen = ev->generation;
                }
                live_lock_release();
                arm_drain_retry_owner();
                return;
            }
            live_ai_handoff_t handoff = {0};
            bool fire = false;
            bool complete_ans = false;
            uint64_t ans_gen = 0U;
            live_lock_acquire();
            if (g_live.draining_rtc_gen == ev->generation) {
                g_live.draining_rtc_gen = 0U;
                cancel_rtc_drain_timer_if_idle_locked();
            }
            if (!g_live.ai_io_stopping && g_live.handover_pending && !g_live.handover_defer &&
                g_live.snap.call.state == XIAOTAI_UI_CALL_ANSWERING &&
                g_live.handover_gen == g_live.snap.call.generation) {
                clear_ai_handoff_locked();
                complete_ans = true;
                ans_gen = g_live.handover_gen;
            } else if (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == ev->generation) {
                if (!g_live.ai_io_stopping && g_live.cloud_online &&
                    g_live.online_gen == g_live.ai_handoff.online_gen &&
                    g_live.snap.call.state == XIAOTAI_UI_CALL_IDLE &&
                    (probe == XIAOTAI_OK || probe == XIAOTAI_ERR_INVALID_STATE)) {
                    handoff = g_live.ai_handoff;
                    fire = true;
                }
                clear_ai_handoff_locked();
            }
            live_lock_release();
            if (complete_ans && ans_gen != 0U) {
                live_session_on_handover_complete(ans_gen, hres);
            } else if (fire) {
                execute_ai_handoff_target_owner(&handoff);
                xiaotai_live_wipe(&handoff, sizeof handoff);
            }
        } else if (answer_priority) {
            live_session_on_handover_complete(hgen, hres);
        }
        return;
    }

    /* Check call RTC generation match first (decoupled from business call.generation). */
    if (g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE &&
        g_live.call_rtc_gen != 0U &&
        g_live.call_rtc_gen == ev->generation) {
        const uint64_t biz_gen = g_live.snap.call.generation;
        const uint8_t state = g_live.snap.call.state;
        const bool incoming = g_live.snap.call.incoming != 0U;
        const bool expired = (incoming || g_live.wechat) && state == XIAOTAI_UI_CALL_CONNECTING &&
                             (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us));
        const bool has_acc = g_live.call_has_access;
        const xiaotai_cloud_service_access_ref ref = g_live.call_access_ref;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        live_lock_release();

        if (expired && (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY ||
                        ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED)) {
            finish_call_owner(biz_gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
            if (state == XIAOTAI_UI_CALL_CONNECTING && has_acc && cs && cops.rtc_connect) {
                if (cops.rtc_connect(cs, ev->generation, ref) != XIAOTAI_OK) {
                    finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
                } else {
                    /* rtc_connect transferred the invitation to RTC teardown. */
                    live_lock_acquire();
                    if (g_live.call_rtc_gen == ev->generation) s_incoming = (voip_rejection_t){0};
                    live_lock_release();
                }
            }
            return;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            if (state == XIAOTAI_UI_CALL_CONNECTING || state == XIAOTAI_UI_CALL_DIALING) {
                bool late_expired = false, timer_failed = false;
                live_lock_acquire();
                if (!g_live.ai_io_stopping && g_live.snap.call.generation == biz_gen &&
                    g_live.call_rtc_gen == ev->generation &&
                    g_live.snap.call.state == state) {
                    if ((incoming || g_live.wechat) &&
                        (g_live.answer_deadline_us <= 0 || deadline_expired(g_live.answer_deadline_us))) {
                        late_expired = true;
                    } else if (g_live.wechat && !g_live.snap.call.cloud_connected &&
                               restart_answer_locked(biz_gen, WECHAT_STAGE_MS)) {
                        timer_failed = true;
                    } else {
                        g_live.snap.call.cloud_connected = 1U;
                        live_publish_locked();
                    }
                }
                live_lock_release();
                if (timer_failed) {
                    finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
                } else if (late_expired) {
                    finish_call_owner(biz_gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
                } else {
                    try_commit_talking_owner(biz_gen);
                }
            }
            return;
        }
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
            const xiaotai_ui_call_reason_t reason =
                state == XIAOTAI_UI_CALL_TALKING ? XIAOTAI_UI_PEER_HANGUP : XIAOTAI_UI_CLOUD_FAILED;
            finish_call_owner(biz_gen, reason, true);
            return;
        }
        return;
    }

    /* Check AI RTC generation match. */
    if (g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.fg_rtc_gen != 0U &&
        g_live.fg_rtc_gen == ev->generation) {
        const uint64_t biz_gen = g_live.snap.ai.generation;
        const uint8_t ai_state = g_live.snap.ai.state;
        const bool has_acc = g_live.fg_has_access;
        const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        char device_id[65];
        char role_id[65];
        memcpy(device_id, g_live.device_id, sizeof device_id);
        memcpy(role_id, g_live.ai_role_id, sizeof role_id);
        const uint32_t hs_timeout =
            g_live.ai_handshake_timeout_ms ? g_live.ai_handshake_timeout_ms : LIVE_AI_HANDSHAKE_TIMEOUT_MS;
        live_lock_release();

        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY) {
            xiaotai_err_t cerr = XIAOTAI_OK;
            if (cs && cops.rtc_connect) {
                cerr = has_acc ? cops.rtc_connect(cs, ev->generation, ref) : XIAOTAI_ERR_INVALID_STATE;
            }
            if (cerr != XIAOTAI_OK) {
                fail_ai_session_owner(biz_gen, ev->generation, "rtc_connect", cerr, true);
            }
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            if (ai_state != XIAOTAI_UI_SESSION_CONNECTING) {
                return;
            }
            if (!cs || !cops.rtc_send_command) {
                fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported",
                                      XIAOTAI_ERR_NOT_SUPPORTED, true);
                return;
            }
            char req_id[XIAOTAI_AI_WIRE_REQUEST_ID_MAX];
            format_ai_request_id(ev->generation, req_id);
            char req_buf[XIAOTAI_AI_WIRE_REQUEST_MAX];
            size_t req_len = 0U;
            const xiaotai_err_t werr =
                xiaotai_ai_wire_start(req_buf, sizeof req_buf, req_id, device_id, role_id, &req_len);
            if (werr != XIAOTAI_OK) {
                fail_ai_session_owner(biz_gen, ev->generation, "start_session_encode", werr, true);
                return;
            }
            uint32_t tid = 0U;
            const xiaotai_err_t terr =
                xiaotai_timer_start(hs_timeout, on_ai_handshake_timeout,
                                    (void *)(uintptr_t)(uint32_t)ev->generation, &tid);
            if (terr != XIAOTAI_OK) {
                fail_ai_session_owner(biz_gen, ev->generation, "start_session_timer", terr, true);
                return;
            }
            bool armed = false;
            live_lock_acquire();
            if (g_live.snap.ai.generation == biz_gen &&
                g_live.fg_rtc_gen == ev->generation &&
                g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
                cancel_ai_connect_timer_locked();
                cancel_ai_handshake_timer_locked();
                g_live.ai_handshake_timer_id = tid;
                g_live.ai_handshake_timer_gen = ev->generation;
                memcpy(g_live.ai_request_id, req_id, sizeof g_live.ai_request_id);
                g_live.ai_handshake_sent = true;
                g_live.ai_handshake_acked = false;
                armed = true;
            }
            live_lock_release();
            if (!armed) {
                xiaotai_timer_cancel(tid);
                return;
            }
            live_ai_io_op_t op = {
                .kind = LIVE_AI_IO_HANDSHAKE,
                .biz_gen = biz_gen,
                .rtc_gen = ev->generation,
                .word = XIAOTAI_AI_WIRE_COMMAND,
                .payload_len = req_len,
                .cs = cs,
                .cops = cops,
            };
            memcpy(op.payload, req_buf, req_len);
            const xiaotai_err_t qerr = enqueue_ai_io(&op);
            if (qerr != XIAOTAI_OK) {
                fail_ai_session_owner(biz_gen, ev->generation, "start_session_enqueue", qerr, true);
            }
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
                   ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
            if (ai_state == XIAOTAI_UI_SESSION_ENDING) {
                /* Record that the remote RTC is dead so a reply-send failure
                 * during ENDING never bounces the dead AI session back to ACTIVE! */
                live_lock_acquire();
                if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING &&
                    g_live.snap.ai.generation == biz_gen &&
                    g_live.fg_rtc_gen == ev->generation) {
                    g_live.ai_handoff_remote_ended = true;
                }
                live_lock_release();
                return;
            }
            if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
                return;
            }
            if (ev->result != XIAOTAI_OK || ai_state == XIAOTAI_UI_SESSION_CONNECTING) {
                const xiaotai_err_t rerr = ev->result != XIAOTAI_OK ? ev->result : XIAOTAI_FAIL;
                fail_ai_session_owner(biz_gen, ev->generation, "rtc_ended", rerr, true);
            } else {
                XIAOTAI_LOGI(LIVE_TAG, "ai rtc ended normally: gen=%llu rtc_gen=%llu",
                             (unsigned long long)biz_gen, (unsigned long long)ev->generation);
                live_lock_acquire();
                end_fg_activity_locked();
                live_lock_release();
                teardown_fg_activity_owner();
            }
        }
        return;
    }

    /* Check Room RTC generation match. */
    if (g_live.snap.room.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.fg_rtc_gen != 0U &&
        g_live.fg_rtc_gen == ev->generation) {
        const bool ready = g_live.fg_has_access && !g_live.join_sent;
        const xiaotai_cloud_service_access_ref ref = g_live.fg_access_ref;
        xiaotai_cloud_service_session *cs = g_live.cloud_session;
        xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
        live_lock_release();
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_READY && ready && cs && cops.rtc_connect) {
            xiaotai_err_t err = cops.rtc_connect(cs, ev->generation, ref);
            if (err) fail_room_owner(ev->generation, "rtc", err);
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            room_command(ev->generation, true, false);
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
            fail_room_owner(ev->generation, "rtc", ev->result ? ev->result : XIAOTAI_FAIL);
        }
        return;
    }

    /* Check View RTC generation match. */
    if ((g_live.snap.view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_closing) &&
        g_live.fg_rtc_gen != 0U &&
        g_live.fg_rtc_gen == ev->generation) {
        if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED) {
            connect_view_locked(g_live.snap.view.generation, ev->generation);
            live_lock_release();
        } else if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED ||
                   ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED) {
            live_lock_release();
            begin_view_teardown_owner();
        } else {
            live_lock_release();
        }
        return;
    }

    live_lock_release();
    live_diag_count_stale();
}

void live_session_on_rtc_event(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!enter_operation()) return;
    live_session_on_rtc_event_impl(ev);
    leave_operation();
}

static bool room_audio(const xiaotai_json_doc_t *doc, int result, const char *name)
{
    int audio = xiaotai_json_get(doc, result, name);
    int64_t n;
    char codec[12];
    return !xiaotai_json_string(doc, xiaotai_json_get(doc, audio, "codec"), codec, sizeof codec, NULL) &&
           !strcmp(codec, "g711a") &&
           !xiaotai_json_int(doc, xiaotai_json_get(doc, audio, "channels"), &n) && n == 1 &&
           !xiaotai_json_int(doc, xiaotai_json_get(doc, audio, "sample_rate"), &n) && n == 8000;
}

static void peer_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    xiaotai_json_doc_t doc;
    xiaotai_json_token_t tokens[48];
    size_t count;
    if (ev->size > sizeof ev->data ||
        xiaotai_json_parse((const char *)ev->data, ev->size, tokens, 48, &count, &doc)) return;
    char room[65];
    if (ev->word == CALL_COMMAND) {
        if (xiaotai_json_string(&doc, xiaotai_json_get(&doc, 0, "room_id"), room, sizeof room, NULL)) return;
        live_lock_acquire();
        uint64_t gen = g_live.snap.call.generation;
        bool match = g_live.call_rtc_gen == ev->generation && g_live.snap.call.state == XIAOTAI_UI_CALL_DIALING &&
                     !g_live.wechat && !g_live.peer_confirmed && room[0] && !strcmp(room, g_live.call_room);
        if (match) {
            g_live.peer_confirmed = true;
            if (g_live.confirm_timer_id) xiaotai_timer_cancel(g_live.confirm_timer_id);
            g_live.confirm_timer_id = 0;
        }
        live_lock_release();
        if (match) {
            XIAOTAI_LOGI(LIVE_TAG, "call rx 0x2000");
            device_answer_owner(gen);
        }
        return;
    }
    int64_t id;
    if (xiaotai_json_int(&doc, xiaotai_json_get(&doc, 0, "id"), &id)) return;
    int result = xiaotai_json_get(&doc, 0, "result");
    int rid = xiaotai_json_get(&doc, result, "room_id");
    live_lock_acquire();
    bool current = !g_live.ai_io_stopping && g_live.fg_rtc_gen == ev->generation && g_live.join_sent;
    bool joining = current && id == 1 && g_live.snap.room.state == XIAOTAI_UI_SESSION_CONNECTING;
    bool mic = current && g_live.mic_pending && id == g_live.mic_request && !g_live.leaving &&
               g_live.snap.room.state == XIAOTAI_UI_SESSION_ACTIVE;
    if (mic) g_live.mic_pending = false;
    /* Older servers return only session_id and audio. The request is bound
     * to one room per RTC generation. Check an echoed room whenever present. */
    bool valid = result >= 0 && tokens[result].type == XIAOTAI_JSON_OBJECT && xiaotai_json_get(&doc, 0, "error") < 0 &&
                 (rid < 0 || (!xiaotai_json_string(&doc, rid, room, sizeof room, NULL) &&
                              !strcmp(room, g_live.active_room.id)));
    if (joining && deadline_expired(g_live.room_deadline_us)) valid = false;
    live_lock_release();
    if (!joining && !mic) return;
    if (joining) {
        char session[65];
        valid = valid && !xiaotai_json_string(&doc, xiaotai_json_get(&doc, result, "session_id"),
                                              session, sizeof session, NULL) && session[0] &&
                room_audio(&doc, result, "input_audio") && room_audio(&doc, result, "output_audio");
    }
    if (!valid) fail_room_owner(ev->generation, joining ? "join_room" : "set_mic_state", XIAOTAI_ERR_INVALID_RESPONSE);
    else if (joining) activate_room(ev->generation);
}

static bool normalize_contact_name(const char *src, char *dst, size_t cap)
{
    if (!src || !dst || cap == 0U) return false;
    size_t used = 0U;
    for (; *src != '\0'; ++src) {
        unsigned char c = (unsigned char)*src;
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f') continue;
        if (used + 1U >= cap) return false;
        if (c >= 'A' && c <= 'Z') c = (unsigned char)(c + 32U);
        dst[used++] = (char)c;
    }
    dst[used] = '\0';
    return used > 0U;
}

static void send_ai_tool_error_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_ai_wire_message_t *msg,
                                     int32_t error_code, const char *status, const char *message)
{
    if (!msg || !msg->reply_required) return;
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool ok_ctx = false;
    live_lock_acquire();
    if (!g_live.ai_io_stopping && g_live.has_cloud_ops && g_live.cloud_session &&
        g_live.cloud_ops.rtc_send_command &&
        g_live.snap.ai.state != XIAOTAI_UI_SESSION_IDLE &&
        g_live.snap.ai.generation == biz_gen &&
        g_live.fg_rtc_gen == rtc_gen) {
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        ok_ctx = true;
    }
    live_lock_release();
    if (!ok_ctx) return;

    live_ai_io_op_t op = {
        .kind = LIVE_AI_IO_SEND_CMD,
        .biz_gen = biz_gen,
        .rtc_gen = rtc_gen,
        .word = XIAOTAI_AI_WIRE_COMMAND,
        .cs = cs,
        .cops = cops,
    };
    size_t len = 0U;
    if (xiaotai_ai_wire_tool_reply((char *)op.payload, sizeof op.payload, msg, false, error_code, status,
                                   message, NULL, NULL, NULL, &len) != XIAOTAI_OK ||
        len == 0U) {
        return;
    }
    op.payload_len = len;
    (void)enqueue_ai_io(&op);
}

static bool is_four_ascii_digits(const char *s)
{
    if (!s) return false;
    for (size_t i = 0U; i < XIAOTAI_UI_ROOM_PASSWORD_DIGITS; ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
    }
    return s[XIAOTAI_UI_ROOM_PASSWORD_DIGITS] == '\0';
}

static void handle_ai_tool_command_owner(uint64_t biz_gen, uint64_t rtc_gen, const xiaotai_ai_wire_message_t *msg)
{
    if (!msg) return;

    switch (msg->tool_kind) {
    case XIAOTAI_AI_WIRE_TOOL_FORBIDDEN:
        XIAOTAI_LOGW(LIVE_TAG, "ai tool forbidden rejected: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        send_ai_tool_error_owner(biz_gen, rtc_gen, msg, -32003, "forbidden", "该操作不允许通过语音控制");
        return;
    case XIAOTAI_AI_WIRE_TOOL_INVALID:
        XIAOTAI_LOGW(LIVE_TAG, "ai tool invalid params rejected: gen=%llu rtc_gen=%llu",
                     (unsigned long long)biz_gen, (unsigned long long)rtc_gen);
        send_ai_tool_error_owner(biz_gen, rtc_gen, msg, -32602, "invalid_params", "语音指令参数无效");
        return;
    case XIAOTAI_AI_WIRE_TOOL_UNKNOWN:
        send_ai_tool_error_owner(biz_gen, rtc_gen, msg, -32601, "unsupported", "不支持的设备动作");
        return;
    case XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT:
    case XIAOTAI_AI_WIRE_TOOL_JOIN_ROOM:
        break;
    default:
        return;
    }

    live_ai_handoff_t handoff = {0};
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    const char *err_status = NULL;
    const char *err_message = NULL;
    int32_t err_code = -32012;
    const char *reply_contact_type = NULL;
    char reply_target_id[65] = {0};
    char reply_matched_name[65] = {0};
    char reply_message[96] = {0};

    live_lock_acquire();
    const bool ai_ready = !g_live.ai_io_stopping &&
                          g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                          g_live.snap.ai.generation == biz_gen &&
                          g_live.fg_rtc_gen == rtc_gen &&
                          g_live.ai_handshake_acked;
    if (!ai_ready) {
        live_lock_release();
        return;
    }
    if (g_live.ai_handoff_pending || g_live.snap.call.state != XIAOTAI_UI_CALL_IDLE) {
        err_status = "busy";
        err_message = "设备当前正忙，无法执行语音控制";
    } else if (!g_live.cloud_online || !g_live.has_cloud_ops || !g_live.cloud_session) {
        err_status = "offline";
        err_message = "设备当前未在线";
    } else if (msg->tool_kind == XIAOTAI_AI_WIRE_TOOL_CALL_CONTACT) {
        char wanted_name[65] = {0};
        const bool has_name = msg->target_name[0] != '\0' &&
                              normalize_contact_name(msg->target_name, wanted_name, sizeof wanted_name);
        const bool has_id = msg->target_id[0] != '\0';
        if (!has_name && !has_id) {
            err_code = -32602;
            err_status = "invalid_params";
            err_message = "缺少呼叫目标联系人";
        } else if (g_live.snap.contacts_generation == 0U) {
            err_status = "not_found";
            err_message = "联系人列表尚未同步";
        } else {
            size_t matches = 0U;
            bool matched_wechat = false;
            uint16_t matched_idx = 0U;

            if (msg->channel != XIAOTAI_AI_WIRE_CHANNEL_WECHAT) {
                for (uint16_t i = 0U; i < g_live.snap.device_count; ++i) {
                    const live_device_entry_t *d = &g_live.devices[i];
                    bool hit = false;
                    if (has_name) {
                        char norm[65] = {0};
                        hit = (normalize_contact_name(d->name, norm, sizeof norm) && strcmp(norm, wanted_name) == 0) ||
                              (!has_id && strcmp(d->id, msg->target_name) == 0);
                        if (hit && has_id && strcmp(d->id, msg->target_id) != 0) hit = false;
                    } else {
                        hit = strcmp(d->id, msg->target_id) == 0;
                    }
                    if (hit) {
                        ++matches;
                        if (matches == 1U) {
                            matched_wechat = false;
                            matched_idx = i;
                        }
                    }
                }
            }
            if (msg->channel != XIAOTAI_AI_WIRE_CHANNEL_DEVICE) {
                for (uint16_t j = 0U; j < g_live.wechat_entry_count; ++j) {
                    const live_wechat_entry_t *w = &g_live.wechats[j];
                    bool hit = false;
                    if (has_name) {
                        char norm[65] = {0};
                        hit = (normalize_contact_name(w->contact.name, norm, sizeof norm) &&
                               strcmp(norm, wanted_name) == 0) ||
                              (!has_id && (strcmp(w->id, msg->target_name) == 0 ||
                                           strcmp(w->contact.wx_user_openid, msg->target_name) == 0));
                        if (hit && has_id && strcmp(w->id, msg->target_id) != 0 &&
                            strcmp(w->contact.wx_user_openid, msg->target_id) != 0) {
                            hit = false;
                        }
                    } else {
                        hit = strcmp(w->id, msg->target_id) == 0 ||
                              strcmp(w->contact.wx_user_openid, msg->target_id) == 0;
                    }
                    if (hit) {
                        ++matches;
                        if (matches == 1U) {
                            matched_wechat = true;
                            matched_idx = j;
                        }
                    }
                }
            }

            if (matches == 0U) {
                err_status = "not_found";
                err_message = "未找到这个联系人";
            } else if (matches > 1U) {
                err_status = "ambiguous_target";
                err_message = "找到多个同名联系人，请说明设备或微信联系人";
            } else if (matched_wechat) {
                const live_wechat_entry_t *w = &g_live.wechats[matched_idx];
                if (!g_live.cloud_ops.voip_call || !g_live.cloud_ops.voip_cancel) {
                    err_status = "unsupported";
                    err_message = "当前不支持微信通话";
                } else if (!w->has_voip_route || !w->contact.wx_user_openid[0]) {
                    err_status = "route_unavailable";
                    err_message = "该微信联系人缺少完整呼叫路由信息";
                } else {
                    handoff.kind = LIVE_AI_HANDOFF_WECHAT_CALL;
                    handoff.biz_gen = biz_gen;
                    handoff.rtc_gen = rtc_gen;
                    handoff.book_gen = g_live.snap.contacts_generation;
                    handoff.online_gen = g_live.online_gen;
                    handoff.wechat_contact = w->contact;
                    handoff.video = msg->media != XIAOTAI_AI_WIRE_MEDIA_AUDIO;
                    reply_contact_type = "wechat_voip";
                    live_copy_utf8(reply_matched_name, sizeof reply_matched_name, w->contact.name);
                    snprintf(reply_message, sizeof reply_message, "正在呼叫%s",
                             reply_matched_name[0] ? reply_matched_name : "微信联系人");
                }
            } else {
                const live_device_entry_t *d = &g_live.devices[matched_idx];
                if (d->online_known && !d->online) {
                    err_status = "offline";
                    err_message = "该设备联系人当前不在线";
                } else if (!g_live.cloud_ops.call_request || !g_live.cloud_ops.rtc_start) {
                    err_status = "unsupported";
                    err_message = "当前不支持设备通话";
                } else {
                    handoff.kind = LIVE_AI_HANDOFF_DEVICE_CALL;
                    handoff.biz_gen = biz_gen;
                    handoff.rtc_gen = rtc_gen;
                    handoff.book_gen = g_live.snap.contacts_generation;
                    handoff.online_gen = g_live.online_gen;
                    handoff.device_index = matched_idx;
                    handoff.video = msg->media == XIAOTAI_AI_WIRE_MEDIA_VIDEO;
                    reply_contact_type = "device_call";
                    live_copy_utf8(reply_target_id, sizeof reply_target_id, d->id);
                    live_copy_utf8(reply_matched_name, sizeof reply_matched_name,
                                   d->name[0] ? d->name : d->id);
                    snprintf(reply_message, sizeof reply_message, "正在呼叫%s", reply_matched_name);
                }
            }
        }
    } else {
        /* XIAOTAI_AI_WIRE_TOOL_JOIN_ROOM: align strictly with ④a cloud_requests.c
         * contract which currently requires a 4-digit room password. Reject missing
         * password up front rather than replying ok and failing downstream. */
        if (!is_four_ascii_digits(msg->room_password)) {
            err_code = -32602;
            err_status = "password_required";
            err_message = "请提供 4 位数字房间密码";
        } else if (!g_live.cloud_ops.room_join || !g_live.cloud_ops.room_assignment ||
                   !g_live.cloud_ops.room_connect || !g_live.cloud_ops.rtc_start) {
            err_status = "unsupported";
            err_message = "当前不支持语音加入房间";
        } else {
            handoff.kind = LIVE_AI_HANDOFF_ROOM_JOIN;
            handoff.biz_gen = biz_gen;
            handoff.rtc_gen = rtc_gen;
            handoff.online_gen = g_live.online_gen;
            memcpy(handoff.room_code, msg->room_code, sizeof handoff.room_code);
            memcpy(handoff.room_password, msg->room_password, sizeof handoff.room_password);
            snprintf(reply_message, sizeof reply_message, "正在加入房间%s", handoff.room_code);
        }
    }

    if (err_status) {
        live_lock_release();
        send_ai_tool_error_owner(biz_gen, rtc_gen, msg, err_code, err_status, err_message);
        xiaotai_live_wipe(&handoff, sizeof handoff);
        return;
    }

    live_ai_io_op_t op = {
        .kind = LIVE_AI_IO_TOOL_HANDOFF,
        .biz_gen = biz_gen,
        .rtc_gen = rtc_gen,
        .word = XIAOTAI_AI_WIRE_COMMAND,
        .cs = g_live.cloud_session,
        .cops = g_live.cloud_ops,
    };
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    (void)cs;
    (void)cops;

    if (msg->reply_required) {
        size_t reply_len = 0U;
        if (xiaotai_ai_wire_tool_reply((char *)op.payload, sizeof op.payload, msg, true, 0, "ok", reply_message,
                                       reply_contact_type, reply_target_id[0] ? reply_target_id : NULL,
                                       reply_matched_name[0] ? reply_matched_name : NULL, &reply_len) != XIAOTAI_OK ||
            reply_len == 0U) {
            live_lock_release();
            xiaotai_live_wipe(&handoff, sizeof handoff);
            return;
        }
        op.payload_len = reply_len;
    }

    g_live.ai_handoff = handoff;
    g_live.ai_handoff_pending = true;
    g_live.ai_handoff_done_pending = false;
    g_live.ai_handoff_reply_failed = false;
    g_live.ai_handoff_wait_drain = false;
    g_live.ai_handoff_remote_ended = false;
    g_live.snap.ai.state = XIAOTAI_UI_SESSION_ENDING;
    live_publish_locked();
    live_lock_release();

    const xiaotai_err_t qerr = enqueue_ai_io(&op);
    xiaotai_live_wipe(&op, sizeof op);
    xiaotai_live_wipe(&handoff, sizeof handoff);
    if (qerr != XIAOTAI_OK) {
        live_lock_acquire();
        if (g_live.ai_handoff_pending && g_live.snap.ai.generation == biz_gen &&
            g_live.fg_rtc_gen == rtc_gen && g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING) {
            g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
            clear_ai_handoff_locked();
            live_publish_locked();
        }
        live_lock_release();
        XIAOTAI_LOGW(LIVE_TAG, "ai tool handoff enqueue failed: gen=%llu err=%d",
                     (unsigned long long)biz_gen, (int)qerr);
        return;
    }
    /* Arm owner watchdog timer so a saturated xiaotai_run queue can never leave
     * the session wedged in ENDING once ai_io_worker completes. */
    arm_drain_retry_owner();
    XIAOTAI_LOGI(LIVE_TAG, "ai tool handoff scheduled: gen=%llu rtc_gen=%llu kind=%d",
                 (unsigned long long)biz_gen, (unsigned long long)rtc_gen, (int)msg->tool_kind);
}

void live_session_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    flush_pending_ai_fail_owner();
    flush_pending_ai_handoff_owner();
    flush_pending_ai_handoff_target_owner();
    flush_pending_view_io_owner();
    if (!ev || ev->generation == 0U) {
        live_diag_count_stale();
        return;
    }
    if (ev->word == CALL_COMMAND || (ev->word & ~1U) == ROOM_COMMAND) {
        live_lock_acquire();
        if (g_live.ai_io_stopping) {
            live_lock_release();
            return;
        }
        ++s_view_depth;
        const bool wx = ev->word == CALL_COMMAND && g_live.wechat;
        const bool confirm = wx && g_live.call_rtc_gen == ev->generation && g_live.snap.call.cloud_connected &&
                             g_live.snap.call.state == XIAOTAI_UI_CALL_CONNECTING && !g_live.confirmed;
        const uint64_t gen = g_live.snap.call.generation;
        if (confirm) g_live.confirmed = true;
        live_lock_release();
        if (confirm) {
            XIAOTAI_LOGI(LIVE_TAG, "wx rx 0x2000 rtc=%llu", (unsigned long long)ev->generation);
            try_commit_talking_owner(gen);
        }
        if (!wx) peer_command(ev);
        if ((ev->word & ~1U) == ROOM_COMMAND) refresh_members(ev->generation);
        live_lock_acquire();
        leave_view_locked();
        live_lock_release();
        return;
    }
    if (!xiaotai_ai_wire_is_command(ev->word)) {
        return;
    }
    if (!enter_operation()) return;

    uint64_t biz_gen = 0U;
    bool handshake_sent = false;
    bool handshake_acked = false;
    char req_id[XIAOTAI_AI_WIRE_REQUEST_ID_MAX] = {0};

    live_lock_acquire();
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_IDLE ||
        g_live.fg_rtc_gen == 0U ||
        g_live.fg_rtc_gen != ev->generation) {
        live_lock_release();
        live_diag_count_stale();
        leave_operation();
        return;
    }
    biz_gen = g_live.snap.ai.generation;
    handshake_sent = g_live.ai_handshake_sent;
    handshake_acked = g_live.ai_handshake_acked;
    if (!handshake_acked) {
        memcpy(req_id, g_live.ai_request_id, sizeof req_id);
    }
    live_lock_release();

    /* Owner-serialized single decode buffer (avoids >1 KiB stack allocation). */
    static xiaotai_ai_wire_message_t s_wire_msg;
    const size_t size = ev->size <= XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX
                            ? (size_t)ev->size
                            : (size_t)XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX;
    xiaotai_ai_wire_read((const char *)ev->data, size, handshake_acked ? NULL : req_id, &s_wire_msg);

    switch (s_wire_msg.kind) {
    case XIAOTAI_AI_WIRE_ACCEPTED: {
        if (!handshake_sent || handshake_acked) {
            leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            cancel_ai_handshake_timer_locked();
        }
        live_lock_release();

        const xiaotai_err_t perr = start_pump_for_gen(ev->generation, LIVE_AUDIO_STREAM_AI, LIVE_VIDEO_STREAM_NONE);
        if (perr == XIAOTAI_OK) {
            bool activated = false;
            live_lock_acquire();
            if (g_live.snap.ai.generation == biz_gen &&
                g_live.fg_rtc_gen == ev->generation &&
                g_live.snap.ai.state == XIAOTAI_UI_SESSION_CONNECTING) {
                g_live.ai_handshake_acked = true;
                g_live.ai_request_id[0] = '\0';
                g_live.ai_round_started = false;
                g_live.snap.ai.state = XIAOTAI_UI_SESSION_ACTIVE;
                g_live.ai_start_us = xiaotai_time_us();
                ++g_live.snap.rounds;
                live_publish_locked();
                activated = true;
            }
            live_lock_release();
            if (activated) {
                XIAOTAI_LOGI(LIVE_TAG, "ai start_session accepted: gen=%llu rtc_gen=%llu",
                             (unsigned long long)biz_gen, (unsigned long long)ev->generation);
            }
        } else {
            live_diag_record_media_failure(biz_gen, XIAOTAI_MEDIA_IO, XIAOTAI_MEDIA_OK, XIAOTAI_OK, perr);
            fail_ai_session_owner(biz_gen, ev->generation, "pump_start", perr, true);
        }
        break;
    }
    case XIAOTAI_AI_WIRE_REFUSED:
        fail_ai_session_owner(biz_gen, ev->generation, "start_session_refused", XIAOTAI_ERR_INVALID_RESPONSE, true);
        break;
    case XIAOTAI_AI_WIRE_UNSUPPORTED:
        fail_ai_session_owner(biz_gen, ev->generation, "start_session_unsupported_audio",
                              XIAOTAI_ERR_NOT_SUPPORTED, true);
        break;
    case XIAOTAI_AI_WIRE_CAPTION:
        if (!handshake_acked || !s_wire_msg.from_ai) break;
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            if (s_wire_msg.emotion[0] != '\0') {
                live_copy_utf8(g_live.snap.ai_emotion, sizeof g_live.snap.ai_emotion, s_wire_msg.emotion);
            }
            if (!s_wire_msg.truncated && s_wire_msg.text[0] != '\0') {
                if (s_wire_msg.pieces && g_live.ai_caption_appending) {
                    const size_t used = strnlen(g_live.snap.ai_text, sizeof(g_live.snap.ai_text) - 1U);
                    if (used + 1U < sizeof(g_live.snap.ai_text)) {
                        live_copy_utf8(g_live.snap.ai_text + used, sizeof(g_live.snap.ai_text) - used, s_wire_msg.text);
                    }
                } else {
                    live_copy_utf8(g_live.snap.ai_text, sizeof g_live.snap.ai_text, s_wire_msg.text);
                }
                g_live.ai_caption_appending = s_wire_msg.pieces && !s_wire_msg.final;
            }
            live_publish_locked();
        }
        live_lock_release();
        break;
    case XIAOTAI_AI_WIRE_ROUND_START:
        if (!handshake_acked) break;
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            g_live.ai_caption_appending = false;
            if (g_live.ai_round_started) {
                ++g_live.snap.rounds;
                live_publish_locked();
            } else {
                g_live.ai_round_started = true;
            }
        }
        live_lock_release();
        break;
    case XIAOTAI_AI_WIRE_ROUND_END:
    case XIAOTAI_AI_WIRE_INTERRUPT:
        if (!handshake_acked) break;
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            g_live.ai_caption_appending = false;
        }
        live_lock_release();
        break;
    case XIAOTAI_AI_WIRE_END:
        XIAOTAI_LOGI(LIVE_TAG, "ai remote end_session: gen=%llu rtc_gen=%llu", (unsigned long long)biz_gen,
                     (unsigned long long)ev->generation);
        live_lock_acquire();
        if (g_live.snap.ai.generation == biz_gen && g_live.fg_rtc_gen == ev->generation) {
            end_fg_activity_locked();
        }
        live_lock_release();
        teardown_fg_activity_owner();
        break;
    case XIAOTAI_AI_WIRE_INVALID:
        XIAOTAI_LOGW(LIVE_TAG, "ai invalid 0x2100 command: gen=%llu rtc_gen=%llu size=%u",
                     (unsigned long long)biz_gen, (unsigned long long)ev->generation, (unsigned)size);
        break;
    case XIAOTAI_AI_WIRE_METHOD:
        if (!handshake_acked) break;
        handle_ai_tool_command_owner(biz_gen, ev->generation, &s_wire_msg);
        break;
    case XIAOTAI_AI_WIRE_OTHER_REPLY:
    default:
        break;
    }
    xiaotai_live_wipe(s_wire_msg.room_password, sizeof s_wire_msg.room_password);
    leave_operation();
}

/* --------------------------------- async owner posting for event injection */

static void call_signal_job(void *ctx)
{
    xiaotai_cloud_service_call_signal *copy = (xiaotai_cloud_service_call_signal *)ctx;
    live_session_on_call_signal(copy);
    xiaotai_mem_free(copy);
}

static void rtc_event_job(void *ctx)
{
    xiaotai_cloud_service_rtc_event *copy = (xiaotai_cloud_service_rtc_event *)ctx;
    live_session_on_rtc_event(copy);
    xiaotai_mem_free(copy);
}

static void rtc_command_job(void *ctx)
{
    xiaotai_cloud_service_rtc_command_event *copy = (xiaotai_cloud_service_rtc_command_event *)ctx;
    live_session_on_rtc_command(copy);
    xiaotai_live_wipe(copy, sizeof(*copy));
    xiaotai_mem_free(copy);
}

xiaotai_err_t xiaotai_live_feed_call_signal(const xiaotai_cloud_service_call_signal *signal)
{
    if (!signal) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_on_owner()) {
        live_session_on_call_signal(signal);
        return XIAOTAI_OK;
    }
    xiaotai_cloud_service_call_signal *copy =
        (xiaotai_cloud_service_call_signal *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*copy));
    if (!copy) return XIAOTAI_ERR_NO_MEM;
    *copy = *signal;
    const xiaotai_err_t err = xiaotai_run(call_signal_job, copy);
    if (err != XIAOTAI_OK) xiaotai_mem_free(copy);
    return err;
}

xiaotai_err_t xiaotai_live_feed_rtc_event(const xiaotai_cloud_service_rtc_event *event)
{
    if (!event) return XIAOTAI_ERR_INVALID_ARG;
    if (event->generation != 0U &&
        (event->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || event->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED)) {
        live_lock_acquire();
        if (g_live.fg_rtc_gen == event->generation &&
            (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ENDING || g_live.ai_handoff_pending)) {
            g_live.ai_handoff_remote_ended = true;
            g_live.ai_handoff_remote_end_rtc_gen = event->generation;
        }
        live_lock_release();
    }
    if (xiaotai_on_owner()) {
        live_session_on_rtc_event(event);
        return XIAOTAI_OK;
    }
    xiaotai_cloud_service_rtc_event *copy =
        (xiaotai_cloud_service_rtc_event *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*copy));
    if (!copy) return XIAOTAI_ERR_NO_MEM;
    *copy = *event;
    const xiaotai_err_t err = xiaotai_run(rtc_event_job, copy);
    if (err != XIAOTAI_OK) xiaotai_mem_free(copy);
    return err;
}

xiaotai_err_t xiaotai_live_feed_rtc_command(const xiaotai_cloud_service_rtc_command_event *event)
{
    if (!event) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_on_owner()) {
        live_session_on_rtc_command(event);
        return XIAOTAI_OK;
    }
    xiaotai_cloud_service_rtc_command_event *copy =
        (xiaotai_cloud_service_rtc_command_event *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*copy));
    if (!copy) return XIAOTAI_ERR_NO_MEM;
    *copy = *event;
    const xiaotai_err_t err = xiaotai_run(rtc_command_job, copy);
    if (err != XIAOTAI_OK) {
        xiaotai_live_wipe(copy, sizeof(*copy));
        xiaotai_mem_free(copy);
    }
    return err;
}

xiaotai_err_t xiaotai_live_complete_handover(uint64_t generation, xiaotai_err_t result)
{
    if (generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
    if (xiaotai_on_owner()) {
        live_session_on_handover_complete(generation, result);
        return XIAOTAI_OK;
    }
    handover_msg_t *msg = (handover_msg_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*msg));
    if (!msg) return XIAOTAI_ERR_NO_MEM;
    msg->generation = generation;
    msg->result = result;
    const xiaotai_err_t err = xiaotai_run(handover_complete_job, msg);
    if (err != XIAOTAI_OK) xiaotai_mem_free(msg);
    return err;
}
