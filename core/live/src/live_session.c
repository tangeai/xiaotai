// SPDX-License-Identifier: MIT
/* Owner-serialized session coordinator for core/desk live business:
 * - lifecycle (reset, worker drain, timers, activity revocation)
 * - shared media / pump / RTC / drain-retry infrastructure
 * - serialized async I/O worker dispatch
 * - top-level owner request, RTC event, and RTC command routing
 * Domain state machines live in live_session_{view,call,room,ai}.c. */
#include "live_session_internal.h"
#include "live_ota.h"
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "live_watch.h"
#include "local.h"
#endif

#include <string.h>

#include "xiaotai/ai_wire.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"

static live_sess_rt_t s_sess;

live_sess_rt_t *live_sess_rt(void)
{
    return &s_sess;
}

static xiaotai_signal_t s_live_progress;
static atomic_bool s_progress_ready;

static void ensure_progress_signal(void)
{
    if (atomic_load(&s_progress_ready)) return;
    /* All callers enter without the session mutex. Serialize construction
     * so contenders never observe a partially initialized semaphore. */
    live_lock_acquire();
    if (!atomic_load(&s_progress_ready) && xiaotai_signal_init(&s_live_progress) == XIAOTAI_OK)
        atomic_store(&s_progress_ready, true);
    live_lock_release();
}

/* Wake workers on owner progress, wire completion or shutdown. Signals
 * coalesce, so callers recheck their predicate and the original deadline.
 * Unrelated framework jobs and external cloud clients have no live callback. */
void live_sess_notify_progress(void)
{
    if (atomic_load(&s_progress_ready)) xiaotai_signal_give(&s_live_progress);
}

bool live_sess_wait_progress(int64_t deadline_us, uint32_t max_ms)
{
    ensure_progress_signal();
    const int64_t left = deadline_us - xiaotai_time_us();
    if (left <= 0 || !atomic_load(&s_progress_ready)) return false;
    const int64_t ms = (left + 999) / 1000;
    (void)xiaotai_signal_take(&s_live_progress, ms < max_ms ? (uint32_t)ms : max_ms);
    return xiaotai_time_us() < deadline_us;
}

static void cancel_rtc_drain_timer_locked(void)
{
    if (g_live.drain_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.drain_timer_id);
        g_live.drain_timer_id = 0U;
    }
    g_live.drain_timer_gen = 0U;
}

static void cancel_sys_pending_timer_locked(void)
{
    if (g_live.sys_pending_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.sys_pending_timer_id);
        g_live.sys_pending_timer_id = 0U;
    }
    g_live.sys_pending_deadline_us = 0;
}

bool live_sess_system_busy_locked(void)
{
    return live_ota_held_locked() || g_live.system_resetting || g_live.reprovision_in_progress ||
           g_live.sys_pending != LIVE_SYS_PENDING_NONE;
}

void live_session_reset_timers_locked(void)
{
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_sess_cancel_waiting_locked();
#endif
    live_sess_cancel_call_timers_locked();
    live_sess_cancel_room_timer_locked();
    live_sess_cancel_ai_connect_timer_locked();
    live_sess_cancel_ai_handshake_timer_locked();
    live_sess_cancel_passive_view_timer_locked();
    cancel_rtc_drain_timer_locked();
    cancel_sys_pending_timer_locked();
}

xiaotai_err_t xiaotai_live_wait_workers_idle(uint32_t timeout_ms)
{
    ensure_progress_signal();
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    for (;;) {
        live_lock_acquire();
        const bool running = g_live.ai_io_reserving || g_live.ai_io_starting ||
                             g_live.ai_io_running || live_sess_call_notice_thread_locked();
        live_lock_release();
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
        if (!running && live_local_sound_idle()) return XIAOTAI_OK;
#else
        if (!running) return XIAOTAI_OK;
#endif
        if (!timeout_ms || xiaotai_time_us() >= deadline) return XIAOTAI_ERR_BUSY;
        if (!live_sess_wait_progress(deadline, 50U) && !atomic_load(&s_progress_ready))
            return XIAOTAI_ERR_BUSY;
    }
}

static bool drain_view_for_reset(void);
static bool drain_pending_cloud_for_reset(void);
static void on_rtc_drain_retry_timeout(void *ctx);

void xiaotai_live_reset(void)
{
    live_lock_ensure();
    live_lock_acquire();
    g_live.ai_io_stopping = true; /* seal admission before dropping the lock */
    if (xiaotai_on_owner() && g_sess.view_depth > g_sess.wire_depth) {
        /* A synchronous device callback cannot wait for its own return. */
        g_sess.deferred_reset = true;
        live_lock_release();
        live_sess_notify_progress();
        return;
    }
    live_lock_release();
    live_sess_notify_progress();
    if (!live_session_prepare_reset()) {
        /* A timed-out drain retains the sealed session, but the caller may
         * retire its binding on return. Join the bounded HTTP worker first. */
        live_sess_join_reject_worker();
        XIAOTAI_LOGW(LIVE_TAG, "reset timed out, retaining sealed session");
        return;
    }
    live_lock_acquire();
    live_session_reset_timers_locked();
    xiaotai_mem_free(g_live.room.members);
    live_view_reset_locked();
    xiaotai_live_wipe(&g_live, sizeof g_live);
    live_lock_release();
    live_diag_reset();
}

void live_sess_leave_view_locked(void)
{
    if (g_sess.view_depth == 1U) live_sess_notify_progress();
    if (--g_sess.view_depth == g_sess.wire_depth && g_sess.deferred_reset && xiaotai_on_owner()) {
        g_sess.deferred_reset = false;
        live_lock_release();
        xiaotai_live_reset();
        live_lock_acquire();
        return;
    }
    if (g_sess.view_depth == 0U && g_sess.wire_depth == 0U &&
        g_live.view_passive_reconcile_needed && g_live.registered && !g_live.ai_io_stopping &&
        xiaotai_framework_active()) {
        live_lock_release();
        live_sess_schedule_passive_view_reconcile();
        live_lock_acquire();
    }
}

bool live_sess_enter_operation(void)
{
    live_lock_acquire();
    const bool admitted = g_live.registered && !g_live.ai_io_stopping;
    if (admitted) ++g_sess.view_depth;
    live_lock_release();
    return admitted;
}

void live_sess_leave_operation(void)
{
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}

static void free_ai_io(live_ai_io_op_t *op)
{
    if (!op) return;
    xiaotai_live_wipe(op, sizeof *op);
    xiaotai_mem_free(op);
}

bool live_session_prepare_reset(void)
{
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_local_sound_pause();
#endif
    live_sess_drop_call_notices();
    live_lock_acquire();
    live_sess_cancel_ai_connect_timer_locked();
    live_sess_cancel_ai_handshake_timer_locked();
    live_sess_cancel_passive_view_timer_locked();
    cancel_rtc_drain_timer_locked();
    cancel_sys_pending_timer_locked();
    g_live.sys_pending = LIVE_SYS_PENDING_NONE;
    g_live.view_passive_reconcile_needed = false;
    g_live.view_passive_backoff_on_drain = false;
    g_live.view_passive_backoff_online_gen = 0U;
    g_live.view_passive_retry_count = 0U;
    g_live.ai_fail_pending = false;
    live_sess_clear_ai_handoff_locked();
    live_sess_clear_ai_handoff_target_locked();
    g_live.ai_cancel_drain_rtc_gen = 0U;
    g_live.ai_end_stop_rtc_gen = 0U;
    g_live.call.lease_retry = false;
    g_live.call.access_retry_gen = 0U;
    memset(g_live.busy, 0, sizeof g_live.busy);
    live_ai_io_op_t *pending[LIVE_AI_IO_CAP];
    const size_t count = g_live.ai_io_count;
    for (size_t i = 0U; i < count; ++i) {
        const size_t idx = (g_live.ai_io_head + i) % LIVE_AI_IO_CAP;
        pending[i] = g_live.ai_io_queue[idx];
        g_live.ai_io_queue[idx] = NULL;
        if (pending[i]->kind == LIVE_VIEW_SUBSCRIBE) {
            g_live.view_subscribing = false;
        } else if (pending[i]->kind == LIVE_VIEW_UNSUBSCRIBE) {
            g_live.view_unsubscribing = false;
        }
    }
    g_live.ai_io_head = 0U;
    g_live.ai_io_count = 0U;
    live_lock_release();
    for (size_t i = 0U; i < count; ++i) free_ai_io(pending[i]);
    if (!drain_view_for_reset()) return false;
    /* Never wipe g_live or drain cloud while an in-flight async worker holds
     * BUSINESS or references g_live/cloud_session. */
    if (xiaotai_live_wait_workers_idle(20000U) != XIAOTAI_OK) return false;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_watch_quiesced();
#endif
    return drain_pending_cloud_for_reset();
}

/* ------------------------------------------- shared media / pump / RTC */

xiaotai_err_t live_sess_stop_pump_if_running(uint64_t generation)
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

xiaotai_err_t live_sess_start_pump_for_gen(uint64_t generation, uint8_t audio_stream, uint8_t video_stream)
{
    xiaotai_err_t (*installed_start)(uint64_t, uint8_t, uint8_t) = NULL;
    xiaotai_live_pump_start_fn legacy_start = NULL;
    void *ctx = NULL;
    live_lock_acquire();
    const bool required = g_sess.view_starting == generation;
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

xiaotai_err_t live_sess_stop_cloud_rtc(uint64_t generation)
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

xiaotai_media_status_t live_sess_stop_media_for_gen(uint64_t generation)
{
    bool started = false;
    xiaotai_media_status_t (*stop)(uint64_t, uint32_t) = NULL;
    live_lock_acquire();
    if (g_live.media_started && g_live.media_gen == generation) {
        g_live.media_started = false;
        g_live.media_gen = 0U;
#if defined(XIAOTAI_LIVE_SURFACE_IO) && XIAOTAI_LIVE_SURFACE_IO
        live_publish_locked(); /* The displayed generation changed, even on a same-call rebind. */
#endif
        started = true;
    }
    stop = live_media_ops()->stop;
    live_lock_release();
    if (!started || !stop || generation == 0U) return XIAOTAI_MEDIA_OK;
    return stop(generation, 0U);
}

/* ------------------------------------------- drain retry & activity mgmt */

static bool has_pending_drain_locked(void)
{
    return g_live.draining_rtc_gen != 0U || live_sess_has_waiting_locked() || live_sess_has_pending_room_drain_locked() || live_sess_has_busy_step_locked() ||
           live_sess_has_pending_view_io_locked() ||
           g_live.ai_fail_pending || g_live.ai_handoff_pending || g_live.ai_handoff_done_pending ||
           g_live.ai_handoff_target_inflight || g_live.ai_handoff_target_done_pending ||
           g_live.call.access_retry_gen != 0U || g_live.call.lease_retry ||
           g_live.view_passive_reconcile_needed ||
           (g_live.sys_pending != LIVE_SYS_PENDING_NONE && !g_live.call.notice_running[LIVE_NOTICE_REJECT]) ||
           g_sess.cancel_pending.attempt ||
           (!g_live.call.notice_running[LIVE_NOTICE_REJECT] && live_sess_has_voip_rejection_locked());
}

void live_sess_cancel_rtc_drain_timer_if_idle_locked(void)
{
    if (!has_pending_drain_locked()) {
        cancel_rtc_drain_timer_locked();
    }
}

/* Independent owner-serialized cloud drain retry timer (zero heap, no 2s cap).
 * Ensures pending room LEFT/leave and old RTC IDLE that hit BUSINESS contention
 * drain automatically once BUSINESS is released, even with no AI worker alive. */
void live_sess_arm_drain_retry_owner(void)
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
    if (!seq) return; /* Only an armed request receives a nonzero sequence. */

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

void live_sess_arm_rtc_drain_retry_owner(uint64_t rtc_gen)
{
    (void)rtc_gen;
    live_sess_arm_drain_retry_owner();
}

static void owner_arm_rtc_drain_job(void *ctx)
{
    (void)ctx;
    live_sess_arm_drain_retry_owner();
}

static bool need_drain_timer_locked(const live_ai_io_op_t *unused)
{
    (void)unused;
    return !g_live.ai_io_stopping && !g_live.drain_timer_id && has_pending_drain_locked();
}

void live_sess_request_drain_retry(void)
{
    if (!xiaotai_framework_active()) return;
    if (xiaotai_on_owner()) {
        live_sess_arm_drain_retry_owner();
        return;
    }
    (void)live_sess_post_until(owner_arm_rtc_drain_job, NULL, xiaotai_time_us() + 500000LL,
                               need_drain_timer_locked, NULL);
}

void live_sess_request_rtc_drain_retry(uint64_t rtc_gen)
{
    if (rtc_gen == 0U) return;
    live_sess_request_drain_retry();
}

static bool answer_handover_ready_locked(void)
{
    const live_call_domain_t *call = &g_live.call;
    return call->handover_gen != 0U && !call->handover_defer &&
           call->lease.active && call->lease.granted &&
           live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING &&
           call->handover_gen == live_snap_locked()->call.generation;
}

static void run_pending_drain_owner(void)
{
    uint64_t drain_gen = 0U;
    /* Snapshot the work due at entry. Owner callbacks can schedule more work
     * while the lock is released. Leave those requests for the next pass. */
    enum {
        DRAIN_ROOM = 1U, DRAIN_CANCEL = 2U, DRAIN_REJECT = 4U, DRAIN_VIEW = 8U,
        DRAIN_ACCESS = 16U, DRAIN_ANSWER = 32U, DRAIN_SYSTEM = 64U, DRAIN_BUSY = 128U,
    };
    unsigned due = 0;
    bool has_ai_handoff = false;

    live_lock_acquire();
    /* Never clear draining_rtc_gen merely because a newer fg_rtc_gen/call_rtc_gen
     * was allocated before actually taking over the RTC slot; only clear once
     * RTC_IDLE succeeds/reports INVALID_STATE, RTC_CLOSED arrives, or a newer
     * rtc_start(DIAL/LISTEN) succeeds via live_sess_clear_older_draining_locked(). */
    if (!g_live.ai_io_stopping && has_pending_drain_locked()) {
        drain_gen = g_live.draining_rtc_gen;
        if (live_sess_has_pending_room_drain_locked()) due |= DRAIN_ROOM;
        if (g_sess.cancel_pending.attempt != 0) due |= DRAIN_CANCEL;
        if (!g_live.call.notice_running[LIVE_NOTICE_REJECT] && live_sess_has_voip_rejection_locked()) due |= DRAIN_REJECT;
        if (live_sess_has_pending_view_io_locked()) due |= DRAIN_VIEW;
        has_ai_handoff = g_live.ai_handoff_pending || g_live.ai_handoff_done_pending ||
                         g_live.ai_handoff_target_inflight || g_live.ai_handoff_target_done_pending;
        if (g_live.call.access_retry_gen != 0U) due |= DRAIN_ACCESS;
        if (g_live.call.lease_retry) due |= DRAIN_ANSWER;
        if (g_live.sys_pending != LIVE_SYS_PENDING_NONE) due |= DRAIN_SYSTEM;
        if (live_sess_has_busy_step_locked()) due |= DRAIN_BUSY;
        if (drain_gen || due) ++g_sess.view_depth;
    }
    live_lock_release();

    if (!drain_gen && !due) {
        if (has_ai_handoff) {
            live_sess_arm_drain_retry_owner();
        }
        return;
    }
    if (due & DRAIN_REJECT) (void)live_sess_flush_voip_rejections();
    if (due & DRAIN_CANCEL) (void)live_sess_flush_voip_cancel();

    if (due & DRAIN_ROOM) {
        (void)live_sess_flush_pending_room_drain();
    }

    xiaotai_err_t rtc_err = XIAOTAI_OK;
    if (drain_gen != 0U) {
        live_lock_acquire();
        const bool end_stop_inflight = !g_live.ai_io_stopping && g_live.ai_end_stop_rtc_gen == drain_gen;
        live_lock_release();
        rtc_err = end_stop_inflight ? XIAOTAI_ERR_BUSY : live_sess_stop_cloud_rtc(drain_gen);
    }
    bool complete_handover = false;
    bool finish_view = false;
    bool release_fg_lease = false;
    bool release_call_lease = false;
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
            } else {
                if (g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == drain_gen) {
                    release_fg_lease = true;
                }
                if (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == drain_gen) {
                    release_call_lease = true;
                }
                if (!g_live.ai_io_stopping && answer_handover_ready_locked()) {
                    /* Incoming answer preemption always takes priority over any stale AI handoff. */
                    live_sess_clear_ai_handoff_locked();
                    complete_handover = true;
                    hgen = g_live.call.handover_gen;
                } else if (!g_live.ai_io_stopping && g_live.ai_handoff_wait_drain &&
                           g_live.ai_handoff.rtc_gen == drain_gen) {
                    if (g_live.call.handover_gen != 0U || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE ||
                        !g_live.cloud_online || g_live.online_gen != g_live.ai_handoff.online_gen) {
                        live_sess_clear_ai_handoff_locked();
                    } else {
                        ai_handoff = g_live.ai_handoff;
                        run_ai_handoff = true;
                        live_sess_clear_ai_handoff_locked();
                    }
                }
            }
        } else if (rtc_err != XIAOTAI_ERR_BUSY) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai_cancel_drain_rtc_gen == drain_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            if (g_live.view_waiting_drain && g_live.fg_rtc_gen == drain_gen) {
                finish_view = true;
            } else {
                if (g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == drain_gen) {
                    release_fg_lease = true;
                }
                if (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == drain_gen) {
                    release_call_lease = true;
                }
                if (g_live.call.handover_gen != 0U) {
                    live_sess_clear_ai_handoff_locked();
                    if (rtc_err == XIAOTAI_ERR_INVALID_STATE && !g_live.ai_io_stopping &&
                        answer_handover_ready_locked()) {
                        complete_handover = true;
                        hgen = g_live.call.handover_gen;
                    } else if (rtc_err != XIAOTAI_ERR_INVALID_STATE) {
                        g_live.call.handover_drain_err = rtc_err;
                    }
                } else if (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == drain_gen) {
                    if (!g_live.ai_io_stopping && rtc_err == XIAOTAI_ERR_INVALID_STATE &&
                        live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
                        g_live.cloud_online && g_live.online_gen == g_live.ai_handoff.online_gen) {
                        ai_handoff = g_live.ai_handoff;
                        run_ai_handoff = true;
                    }
                    live_sess_clear_ai_handoff_locked();
                }
            }
        }
    }
    live_sess_cancel_rtc_drain_timer_if_idle_locked();
    live_lock_release();

    if (finish_view) {
        live_sess_complete_view_drain_owner(drain_gen, rtc_err);
    }
    if (release_fg_lease) {
        live_sess_lease_release_owner(&g_live.fg_lease);
    }
    if (release_call_lease) {
        live_sess_lease_release_owner(&g_live.call.lease);
    }
    if ((due & DRAIN_ANSWER) || release_fg_lease) {
        live_sess_retry_answer_lease_owner();
    }
    if (due & DRAIN_ACCESS) {
        live_sess_retry_voip_access_owner();
    }
    if (due & DRAIN_BUSY) {
        live_sess_run_busy_steps_owner();
    }
    /* Execute AI handoff target while STILL holding g_sess.view_depth so concurrent
     * xiaotai_live_reset() cannot tear down cs before async handoff starts! */
    if (run_ai_handoff) {
        live_sess_execute_ai_handoff_target_owner(&ai_handoff);
        xiaotai_live_wipe(&ai_handoff, sizeof ai_handoff);
    }
    if (due & DRAIN_SYSTEM) {
        live_sess_try_complete_pending_system_action_owner();
    }
    live_lock_acquire();
    live_sess_cancel_rtc_drain_timer_if_idle_locked();
    reschedule = !g_live.ai_io_stopping && has_pending_drain_locked();
    live_sess_leave_view_locked();
    live_lock_release();

    if (complete_handover && hgen != 0U) {
        live_session_on_handover_complete(hgen, XIAOTAI_OK);
    }
    if (reschedule) {
        live_sess_arm_drain_retry_owner();
    }
}

static void owner_run_drain_job(void *ctx)
{
    (void)ctx;
    live_sess_flush_pending_ai_handoff_owner();
    live_sess_flush_pending_ai_handoff_target_owner();
    run_pending_drain_owner();
    live_sess_run_waiting_owner();
}

void live_sess_post_wire_drain_if_needed(void)
{
    live_lock_acquire();
    const bool need_drain = !g_live.ai_io_stopping && has_pending_drain_locked();
    live_lock_release();
    if (need_drain && xiaotai_run(owner_run_drain_job, NULL) != XIAOTAI_OK) {
        live_sess_request_drain_retry();
    }
}

static void on_rtc_drain_retry_timeout(void *ctx)
{
    live_sess_flush_pending_ai_fail_owner();
    live_sess_ai_post_handoff_done_job_owner();
    live_sess_ai_post_handoff_target_done_job_owner();
    live_sess_flush_pending_view_io_owner();
    const uint32_t expected_lo = (uint32_t)(uintptr_t)ctx;
    bool matched = false;
    bool need_passive_reconcile = false;

    live_lock_acquire();
    if (g_live.drain_timer_id != 0U && (uint32_t)g_live.drain_timer_gen == expected_lo) {
        g_live.drain_timer_id = 0U;
        g_live.drain_timer_gen = 0U;
        need_passive_reconcile = !g_live.ai_io_stopping && g_live.view_passive_reconcile_needed;
        matched = !g_live.ai_io_stopping && has_pending_drain_locked();
    }
    live_lock_release();

    if (need_passive_reconcile) {
        live_sess_reconcile_passive_view_owner();
    }
    if (matched) {
        run_pending_drain_owner();
        live_sess_run_waiting_owner();
    }
}

/* Re-verify a previously BUSY draining RTC generation per cloud_service.h:354-360
 * so a single dropped RTC_CLOSED event never permanently wedges future answers.
 * Clears draining_rtc_gen ONLY when IDLE returns XIAOTAI_OK (truly drained);
 * keeps draining_rtc_gen intact when still XIAOTAI_ERR_BUSY. */
xiaotai_err_t live_sess_recheck_draining_rtc_owner(void)
{
    uint64_t drain_gen = 0U;
    bool end_stop_inflight = false;
    live_lock_acquire();
    drain_gen = g_live.draining_rtc_gen;
    end_stop_inflight = drain_gen != 0U && !g_live.ai_io_stopping && g_live.ai_end_stop_rtc_gen == drain_gen;
    live_lock_release();
    if (drain_gen == 0U) return XIAOTAI_OK;
    if (end_stop_inflight) {
        live_sess_arm_drain_retry_owner();
        return XIAOTAI_ERR_BUSY;
    }

    const xiaotai_err_t err = live_sess_stop_cloud_rtc(drain_gen);
    if (err == XIAOTAI_OK) {
        bool finish_view = false;
        bool release_fg = false;
        bool release_call = false;
        live_lock_acquire();
        if (g_live.draining_rtc_gen == drain_gen) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == drain_gen) {
                live_sess_clear_ai_handoff_locked();
            }
            if (xiaotai_on_owner()) live_sess_cancel_rtc_drain_timer_if_idle_locked();
            finish_view = g_live.view_waiting_drain && g_live.fg_rtc_gen == drain_gen;
            if (!finish_view) {
                release_fg = g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == drain_gen;
                release_call = g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == drain_gen;
            }
        }
        live_lock_release();
        if (finish_view && xiaotai_on_owner()) {
            live_sess_complete_view_drain_owner(drain_gen, XIAOTAI_OK);
        }
        if (release_fg && xiaotai_on_owner()) {
            live_sess_lease_release_owner(&g_live.fg_lease);
        }
        if (release_call && xiaotai_on_owner()) {
            live_sess_lease_release_owner(&g_live.call.lease);
        }
    } else if (err == XIAOTAI_ERR_BUSY) {
        live_sess_arm_drain_retry_owner();
    } else {
        bool finish_view = false;
        bool release_fg = false;
        bool release_call = false;
        live_lock_acquire();
        if (g_live.draining_rtc_gen == drain_gen) {
            g_live.draining_rtc_gen = 0U;
            if (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == drain_gen) {
                live_sess_clear_ai_handoff_locked();
            }
            if (xiaotai_on_owner()) live_sess_cancel_rtc_drain_timer_if_idle_locked();
            if (g_live.view_waiting_drain && g_live.fg_rtc_gen == drain_gen) {
                finish_view = true;
            } else {
                release_fg = g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == drain_gen;
                release_call = g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == drain_gen;
            }
        }
        live_lock_release();
        if (finish_view && xiaotai_on_owner()) {
            live_sess_complete_view_drain_owner(drain_gen, err);
        }
        if (release_fg && xiaotai_on_owner()) {
            live_sess_lease_release_owner(&g_live.fg_lease);
        }
        if (release_call && xiaotai_on_owner()) {
            live_sess_lease_release_owner(&g_live.call.lease);
        }
    }
    return err;
}

void live_sess_clear_older_draining_locked(uint64_t started_rtc_gen)
{
    if (g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen < started_rtc_gen) {
        g_live.draining_rtc_gen = 0U;
        if (xiaotai_on_owner()) {
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
        }
    }
}

static bool lease_key_eq(xiaotai_lease_key_t a, xiaotai_lease_key_t b)
{
    return a.id != 0U && a.id == b.id && a.generation == b.generation;
}

void live_sess_lease_release_owner(live_lease_t *slot)
{
    if (!slot) return;
    xiaotai_lease_key_t key = {0};
    bool active = false;
    live_lock_acquire();
    if (slot->active && slot->key.id != 0U && slot->key.generation != 0U) {
        key = slot->key;
        active = true;
    }
    *slot = (live_lease_t){0};
    if (slot == &g_live.fg_lease) g_live.fg_lease_draining_rtc_gen = 0U;
    else if (slot == &g_live.call.lease) g_live.call.lease_draining_rtc_gen = 0U;
    live_lock_release();
    if (!active || !xiaotai_framework_active() || !xiaotai_on_owner()) return;

    xiaotai_lease_snapshot_t snap = {0};
    if (xiaotai_lease_snapshot(key, &snap) != XIAOTAI_OK) return;
    if (snap.pending != 0U) {
        (void)xiaotai_lease_cancel(key);
        if (xiaotai_lease_snapshot(key, &snap) != XIAOTAI_OK) return;
    }
    if (snap.held != 0U) {
        (void)xiaotai_lease_confirm_return(key, snap.held);
        if (xiaotai_lease_snapshot(key, &snap) != XIAOTAI_OK) return;
    }
    if (snap.recovering != 0U) {
        (void)xiaotai_lease_confirm_recovery(key, snap.recovering);
    }
    bool should_reconcile = false;
    live_lock_acquire();
    should_reconcile = !g_live.ai_io_stopping &&
                       live_snap_locked()->binding.state == XIAOTAI_UI_BOUND &&
                       g_live.cloud_online &&
                       !g_live.view_passive &&
                       !g_live.view_passive_backoff_on_drain &&
                       g_live.view_passive_retry_timer_id == 0U &&
                       !live_sess_system_busy_locked();
    live_lock_release();
    if (should_reconcile) {
        live_sess_schedule_passive_view_reconcile();
    }
}

bool live_sess_fg_lease_usable_owner(void)
{
    xiaotai_lease_key_t key = {0};
    xiaotai_lease_key_t media_key = {0};
    bool ok = false;
    bool has_media = false;
    live_lock_acquire();
    if (g_live.fg_lease.active && g_live.fg_lease.granted &&
        !g_live.fg_lease.returning && !g_live.fg_lease.reclaimed) {
        key = g_live.fg_lease.key;
        ok = true;
    }
    if (ok && g_live.view_media_lease.active) {
        if (!g_live.view_media_lease.granted || g_live.view_media_lease.returning ||
            g_live.view_media_lease.reclaimed) {
            ok = false;
        } else {
            media_key = g_live.view_media_lease.key;
            has_media = true;
        }
    }
    live_lock_release();
    if (!ok || !xiaotai_framework_active() || !xiaotai_on_owner()) return false;
    xiaotai_lease_snapshot_t snap = {0};
    if (xiaotai_lease_snapshot(key, &snap) != XIAOTAI_OK) return false;
    if (snap.returning != 0U || snap.recovering != 0U || snap.held == 0U) {
        live_lock_acquire();
        if (g_live.fg_lease.active && lease_key_eq(g_live.fg_lease.key, key)) {
            if (snap.returning != 0U) g_live.fg_lease.returning = true;
            if (snap.recovering != 0U) g_live.fg_lease.reclaimed = true;
        }
        live_lock_release();
        return false;
    }
    if (has_media) {
        xiaotai_lease_snapshot_t msnap = {0};
        if (xiaotai_lease_snapshot(media_key, &msnap) != XIAOTAI_OK) return false;
        if (msnap.returning != 0U || msnap.recovering != 0U || msnap.held == 0U) {
            live_lock_acquire();
            if (g_live.view_media_lease.active && lease_key_eq(g_live.view_media_lease.key, media_key)) {
                if (msnap.returning != 0U) g_live.view_media_lease.returning = true;
                if (msnap.recovering != 0U) g_live.view_media_lease.reclaimed = true;
            }
            live_lock_release();
            return false;
        }
    }
    return true;
}

void live_sess_cancel_pending_fg_owner(bool count_failure)
{
    live_lease_t lease = {0};
    bool had = false;
    live_lock_acquire();
    if (g_live.pending_fg.lease.active) {
        lease = g_live.pending_fg.lease;
        had = true;
        xiaotai_live_wipe(&g_live.pending_fg, sizeof g_live.pending_fg);
        if (count_failure) live_view_count_last_failures_locked();
        live_publish_locked();
    }
    live_lock_release();
    if (had) {
        live_sess_lease_release_owner(&lease);
    }
}

void live_sess_cancel_pending_dial_owner(bool publish_failure)
{
    uint64_t gen = 0U;
    bool had = false;
    live_lock_acquire();
    if (g_live.call.pending_dial.active) {
        gen = g_live.call.pending_dial.biz_gen;
        g_live.call.pending_dial = (live_pending_dial_t){0};
        had = true;
        live_publish_locked();
    }
    live_lock_release();
    if (had) {
        live_sess_lease_release_owner(&g_live.call.lease);
        if (publish_failure && gen != 0U) live_sess_publish_dial_failure(gen);
    }
}

live_sess_fg_cleanup_t live_sess_teardown_fg_activity_owner(void)
{
    live_sess_fg_cleanup_t cleanup = {0};
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool rtc_started = false;
    bool was_room = false;
    bool preserve_assignment = false;
    bool stopping = false;
    xiaotai_cloud_service_room room_copy = {0};
    xiaotai_cloud_service_link link_copy = {0};

    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;

    live_lock_acquire();
    if (live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
        g_live.view_closing || g_live.view_waiting_drain) {
        live_lock_release();
        live_sess_begin_view_teardown_owner();
        return cleanup;
    }
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    stopping = g_live.ai_io_stopping;
    rtc_gen = g_live.fg_rtc_gen;
    rtc_started = g_live.fg_rtc_started;
    const bool guarded = live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
    if (guarded) ++g_sess.view_depth;
    g_live.fg_rtc_gen = 0U;
    g_live.fg_rtc_started = false;
    if (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE) {
        biz_gen = live_snap_locked()->ai.generation;
        if (rtc_gen != 0U && rtc_started && g_live.ai_io_running) {
            g_live.ai_cancel_drain_rtc_gen = rtc_gen;
        }
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
        live_view_set_ai_elapsed_s_locked(0U);
        g_live.ai_start_us = 0;
        g_live.fg_has_access = false;
        live_sess_clear_ai_protocol_locked();
        live_sess_clear_ai_handoff_locked();
    } else if (live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE) {
        biz_gen = live_snap_locked()->room.generation;
        was_room = true;
        preserve_assignment = g_live.room.exit_policy == ROOM_KEEP_ASSIGNMENT;
        g_live.room.exit_policy = ROOM_RELEASE_ASSIGNMENT;
        char saved_code[8] = {0};
        if (preserve_assignment) {
            memcpy(saved_code, live_snap_locked()->room_code, sizeof saved_code);
        }
        room_copy = g_live.room.active;
        link_copy.room = g_live.room.active;
        memcpy(link_copy.session_id, g_live.room.session_id, sizeof link_copy.session_id);
        (void)live_view_room_step_locked(ROOM_END);
        live_view_set_room_elapsed_s_locked(0U);
        g_live.room.start_us = 0;
        g_live.fg_has_access = false;
        live_sess_clear_room_private_locked();
        if (preserve_assignment) {
            live_view_restore_room_code_locked(saved_code);
        }
    }
    if (biz_gen != 0U) live_publish_locked();
    live_lock_release();

    if (rtc_gen != 0U) {
        cleanup.pump = live_sess_stop_pump_if_running(rtc_gen);
        cleanup.media = live_sess_stop_media_for_gen(rtc_gen);
    }
    xiaotai_err_t left_err = XIAOTAI_OK;
    xiaotai_err_t leave_err = XIAOTAI_OK;
    if (was_room && has_cloud && room_copy.id[0] != '\0') {
        if (cops.room_presence && link_copy.session_id[0] != '\0')
            left_err = cops.room_presence(cs, &link_copy, XIAOTAI_CLOUD_SERVICE_LEFT);
        if (!preserve_assignment && cops.room_leave)
            leave_err = cops.room_leave(cs, &room_copy);
    }
    const bool need_left = was_room && has_cloud && left_err == XIAOTAI_ERR_BUSY;
    const bool need_leave = !preserve_assignment && was_room && has_cloud && leave_err == XIAOTAI_ERR_BUSY;
    if (need_left || need_leave) {
        live_lock_acquire();
        g_live.room.drain = (need_left ? ROOM_DRAIN_LEFT : 0U) |
                            (need_leave ? ROOM_DRAIN_LEAVE : 0U);
        g_live.room.drain_link = link_copy;
        live_lock_release();
    }
    bool arm_retry = need_left || need_leave;
    bool hold_lease_for_drain = false;
    if (rtc_gen != 0U && rtc_started) {
        const xiaotai_err_t rtc_err = has_cloud && cops.rtc_start
            ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen) : XIAOTAI_OK;
        cleanup.cloud = rtc_err;
        live_lock_acquire();
        if (rtc_err == XIAOTAI_ERR_BUSY) {
            g_live.draining_rtc_gen = rtc_gen;
            g_live.call.handover_drain_err = XIAOTAI_OK;
            if (g_live.fg_lease.active && !stopping) {
                g_live.fg_lease_draining_rtc_gen = rtc_gen;
                hold_lease_for_drain = true;
            }
            arm_retry = true;
        } else if (rtc_err != XIAOTAI_OK) {
            if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
                live_sess_cancel_rtc_drain_timer_if_idle_locked();
            }
            if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            if (g_live.call.handover_gen != 0U) g_live.call.handover_drain_err = rtc_err;
        } else {
            if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
                live_sess_cancel_rtc_drain_timer_if_idle_locked();
            }
            if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
        }
        live_lock_release();
    }
    if (!hold_lease_for_drain) {
        live_sess_lease_release_owner(&g_live.fg_lease);
    }
    if (arm_retry) {
        live_sess_arm_drain_retry_owner();
    }
    if (guarded) {
        live_lock_acquire();
        live_sess_leave_view_locked();
        live_lock_release();
    }
    bool check_sys = false;
    live_lock_acquire();
    check_sys = !g_live.ai_io_stopping && g_live.sys_pending != LIVE_SYS_PENDING_NONE;
    live_lock_release();
    if (check_sys) live_sess_try_complete_pending_system_action_owner();
    return cleanup;
}

bool live_sess_foreground_open_locked(void)
{
    return live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
           live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE ||
           g_live.view_passive || g_live.view_closing || g_live.view_waiting_drain ||
           live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
}

bool live_sess_session_open_locked(void)
{
    return live_sess_foreground_open_locked() || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE ||
           g_live.pending_fg.lease.active || g_live.call.pending_dial.active ||
           g_live.fg_lease.active || g_live.view_media_lease.active || g_live.call.lease.active;
}

static bool system_drain_converged_locked(void)
{
    return !live_sess_session_open_locked() && !live_sess_has_pending_view_io_locked() &&
           g_live.draining_rtc_gen == 0U && g_live.call.notice_count == 0U &&
           !live_sess_has_voip_rejection_locked() && !g_live.call.notice_running[LIVE_NOTICE_REJECT] &&
           (!xiaotai_framework_active() || xiaotai_lease_idle());
}

static void on_sys_pending_timeout(void *ctx)
{
    (void)ctx;
    if (!live_sess_enter_operation()) return;
    live_lock_acquire();
    g_live.sys_pending_timer_id = 0U;
    live_lock_release();
    live_sess_try_complete_pending_system_action_owner();
    live_sess_leave_operation();
}

void live_sess_try_complete_pending_system_action_owner(void)
{
    live_sys_pending_t kind = LIVE_SYS_PENDING_NONE;
    xiaotai_err_t (*fn)(void *ctx) = NULL;
    void *ctx = NULL;
    bool need_arm = false;

    live_lock_acquire();
    if (g_live.ai_io_stopping || g_live.sys_pending == LIVE_SYS_PENDING_NONE) {
        live_lock_release();
        return;
    }
    const bool converged = system_drain_converged_locked();
    const bool expired = g_live.sys_pending_deadline_us > 0 &&
                         live_sess_deadline_expired(g_live.sys_pending_deadline_us);
    if (!converged && (!expired || g_live.call.notice_running[LIVE_NOTICE_REJECT] ||
                       live_sess_has_voip_rejection_locked())) {
        need_arm = (g_live.sys_pending_timer_id == 0U);
        live_lock_release();
        if (need_arm) {
            uint32_t tid = 0U;
            if (xiaotai_timer_start(LIVE_SYS_DRAIN_TIMEOUT_MS, on_sys_pending_timeout, NULL, &tid) == XIAOTAI_OK) {
                live_lock_acquire();
                if (!g_live.ai_io_stopping && g_live.sys_pending != LIVE_SYS_PENDING_NONE &&
                    g_live.sys_pending_timer_id == 0U) {
                    g_live.sys_pending_timer_id = tid;
                    tid = 0U;
                }
                live_lock_release();
                if (tid != 0U) xiaotai_timer_cancel(tid);
            }
        }
        live_sess_arm_drain_retry_owner();
        return;
    }
    kind = g_live.sys_pending;
    g_live.sys_pending = LIVE_SYS_PENDING_NONE;
    cancel_sys_pending_timer_locked();
    if (kind == LIVE_SYS_PENDING_REPROVISION) fn = g_live.system_hooks.reprovision;
    else if (kind == LIVE_SYS_PENDING_FACTORY_RESET) fn = g_live.system_hooks.factory_reset;
    ctx = g_live.system_hooks.ctx;
    live_sess_cancel_rtc_drain_timer_if_idle_locked();
    live_lock_release();
    live_sess_warn_call_notices("system action");

    if (!fn) {
        live_lock_acquire();
        if (!g_live.ai_io_stopping) {
            if (kind == LIVE_SYS_PENDING_REPROVISION) g_live.reprovision_in_progress = false;
            else if (kind == LIVE_SYS_PENDING_FACTORY_RESET) g_live.system_resetting = false;
            live_publish_locked();
        }
        live_lock_release();
        live_sess_schedule_passive_view_reconcile();
        return;
    }

    if (kind == LIVE_SYS_PENDING_REPROVISION) {
        const xiaotai_err_t rerr = fn(ctx);
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "reprovision failed: err=%d", (int)rerr);
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "reprovision triggered");
        }
        live_lock_acquire();
        if (!g_live.ai_io_stopping) {
            g_live.reprovision_in_progress = false;
            if (rerr != XIAOTAI_OK) live_view_count_last_failures_locked();
            live_publish_locked();
        }
        live_lock_release();
        live_sess_schedule_passive_view_reconcile();
    } else if (kind == LIVE_SYS_PENDING_FACTORY_RESET) {
        const xiaotai_err_t ferr = fn(ctx);
        if (ferr != XIAOTAI_OK) {
            XIAOTAI_LOGE(LIVE_TAG, "factory reset trigger failed: err=%d", (int)ferr);
            live_lock_acquire();
            if (!g_live.ai_io_stopping) {
                g_live.system_resetting = false;
                live_view_count_last_failures_locked();
                live_publish_locked();
            }
            live_lock_release();
            live_sess_schedule_passive_view_reconcile();
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "factory reset triggered");
        }
    }
}

/* No caller-owned pointer is queued. Only the owner can return the lease.
 * If the framework has stopped, it already discarded the lease. */
static void close_view_for_reset(void *ctx)
{
    (void)ctx;
    live_lock_acquire();
    /* An AI dial awaiting READY owns the backend needed to reject a ringing call. */
    const bool close_view = g_live.ai_io_stopping &&
        (live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
         g_live.view_closing || g_live.view_waiting_drain);
    const bool close_other = g_live.ai_io_stopping && !close_view && live_sess_foreground_open_locked();
    const uint64_t call = g_live.ai_io_stopping && live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE
                              ? live_snap_locked()->call.generation : 0;
    ++g_sess.view_depth;
    live_lock_release();
    live_sess_cancel_pending_fg_owner(false);
    live_sess_cancel_pending_dial_owner(false);
    if (close_view) live_sess_begin_view_teardown_owner();
    if (close_other) (void)live_sess_teardown_fg_activity_owner();
    if (call) live_sess_finish_call_owner(call, XIAOTAI_UI_LOCAL_HANGUP, true);
    /* Guarantee zero leaked/reclaimed leases after synchronous teardown. */
    live_sess_lease_release_owner(&g_live.fg_lease);
    live_sess_lease_release_owner(&g_live.view_media_lease);
    live_sess_lease_release_owner(&g_live.call.lease);
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
}

static bool drain_view_for_reset(void)
{
    const int64_t deadline = xiaotai_time_us() + 20000000LL;
    bool queued = false;
    do {
        live_lock_acquire();
        const bool busy = g_sess.view_depth != 0U;
        const bool open = live_sess_session_open_locked();
        live_lock_release();
        if (!busy && !open) return true;
        if (!busy && (xiaotai_on_owner() || !xiaotai_framework_active())) {
            close_view_for_reset(NULL);
        } else if (!busy && !queued) {
            queued = live_sess_post_until(close_view_for_reset, NULL, deadline, NULL, NULL) == XIAOTAI_OK;
        }
    } while (live_sess_wait_progress(deadline, 50U));
    live_lock_acquire();
    const bool closed = !g_sess.view_depth && !live_sess_session_open_locked();
    live_lock_release();
    return closed;
}

static bool drain_pending_cloud_for_reset(void)
{
    /* Reset disabled the retry timer and waited for owner callbacks and
     * workers to exit. Complete any outstanding room cleanup (LEFT/leave)
     * and RTC drain before the session handle disappears. */
    const int64_t deadline = xiaotai_time_us() + 20000000LL;
    bool last = false;
    for (;;) {
        live_lock_acquire();
        const bool running = g_live.call.notice_running[LIVE_NOTICE_REJECT];
        if (last && !running) live_sess_expire_rejections_locked();
        bool reject_busy = running || live_sess_has_voip_rejection_locked();
        live_lock_release();
        if (!last && reject_busy) reject_busy = live_sess_flush_voip_rejections();
        const xiaotai_err_t cancel_err = live_sess_flush_voip_cancel();
        const xiaotai_err_t room_err = live_sess_flush_pending_room_drain();
        const xiaotai_err_t rtc_err = live_sess_recheck_draining_rtc_owner();
        if (!reject_busy && cancel_err != XIAOTAI_ERR_BUSY && room_err != XIAOTAI_ERR_BUSY &&
            rtc_err != XIAOTAI_ERR_BUSY) return true;
        if (last) return false;
        last = !live_sess_wait_progress(deadline, 20U);
    }
}

/* Unified XIAOTAI_EVENT_LEASE_CHANGED handler on the framework owner task. */
void live_session_on_lease_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_lease_event_t)) return;
    if (!live_sess_enter_operation()) return;

    const xiaotai_lease_event_t ev = *(const xiaotai_lease_event_t *)event->data;
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    live_watch_lease_owner(&ev);
#endif

    switch (ev.change) {
    case XIAOTAI_LEASE_GRANTED: {
        bool promote_fg = false;
        live_pending_fg_t pfg = {0};
        bool promote_dial = false;
        live_pending_dial_t pdial = {0};
        uint32_t dial_mask = 0U;
        bool promote_answer = false;
        uint64_t ans_gen = 0U;
        bool release_orphan_call = false;

        live_lock_acquire();
        if (g_live.pending_fg.lease.active && !g_live.pending_fg.lease.granted &&
            lease_key_eq(g_live.pending_fg.lease.key, ev.key)) {
            pfg = g_live.pending_fg;
            xiaotai_live_wipe(&g_live.pending_fg, sizeof g_live.pending_fg);
            promote_fg = true;
        } else if (g_live.call.lease.active && !g_live.call.lease.granted &&
                   lease_key_eq(g_live.call.lease.key, ev.key)) {
            g_live.call.lease.granted = true;
            if (g_live.call.pending_dial.active) {
                pdial = g_live.call.pending_dial;
                dial_mask = g_live.call.lease.mask;
                g_live.call.pending_dial = (live_pending_dial_t){0};
                promote_dial = true;
            } else if (g_live.call.handover_gen != 0U && live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING) {
                ans_gen = live_snap_locked()->call.generation;
                promote_answer = true;
            } else {
                release_orphan_call = true;
            }
        }
        live_lock_release();

        if (promote_fg) {
            xiaotai_lease_snapshot_t snap = {0};
            const bool usable = xiaotai_lease_snapshot(pfg.lease.key, &snap) == XIAOTAI_OK &&
                                snap.held == pfg.lease.mask && snap.pending == 0U && snap.returning == 0U;
            bool sys_busy = false;
            live_lock_acquire();
            sys_busy = g_live.ai_io_stopping || live_sess_system_busy_locked();
            if (usable && !sys_busy) {
                g_live.fg_lease = pfg.lease;
                g_live.fg_lease.granted = true;
                g_live.fg_lease_draining_rtc_gen = 0U;
            }
            live_lock_release();
            if (!usable || sys_busy) {
                live_sess_lease_release_owner(&pfg.lease);
            } else if (pfg.kind == LIVE_PENDING_FG_AI) {
                live_sess_continue_ai_with_lease_owner(pfg.biz_gen);
            } else if (pfg.kind == LIVE_PENDING_FG_ROOM) {
                live_sess_continue_room_with_lease_owner(
                    pfg.biz_gen, pfg.room_has_invite ? &pfg.room_invite : NULL, pfg.room_mode);
            }
            xiaotai_live_wipe(&pfg, sizeof pfg);
        } else if (promote_dial) {
            xiaotai_lease_snapshot_t snap = {0};
            const bool usable = xiaotai_lease_snapshot(ev.key, &snap) == XIAOTAI_OK &&
                                snap.held == dial_mask && snap.pending == 0U && snap.returning == 0U;
            if (!usable) {
                live_sess_lease_release_owner(&g_live.call.lease);
                live_sess_publish_dial_failure(pdial.biz_gen);
            } else {
                live_sess_continue_dial_with_lease_owner(pdial.biz_gen, pdial.book_gen, pdial.index, pdial.action);
            }
        } else if (promote_answer) {
            live_sess_on_answer_lease_granted_owner(ans_gen);
        } else if (release_orphan_call) {
            live_sess_lease_release_owner(&g_live.call.lease);
        }
        break;
    }
    case XIAOTAI_LEASE_RETURN_REQUESTED: {
        bool fg_hit = false;
        bool fg_is_view = false;
        bool fg_is_open = false;
        bool fg_is_draining = false;
        bool call_hit = false;
        bool call_is_open = false;
        bool call_is_draining = false;
        uint64_t call_gen = 0U;

        live_lock_acquire();
        if (g_live.fg_lease.active && lease_key_eq(g_live.fg_lease.key, ev.key)) {
            g_live.fg_lease.returning = true;
            fg_hit = true;
            fg_is_view = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
                         g_live.view_closing || g_live.view_waiting_drain;
            fg_is_open = live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
                         live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
            fg_is_draining = g_live.fg_lease_draining_rtc_gen != 0U &&
                             g_live.draining_rtc_gen == g_live.fg_lease_draining_rtc_gen;
        } else if (g_live.view_media_lease.active && lease_key_eq(g_live.view_media_lease.key, ev.key)) {
            g_live.view_media_lease.returning = true;
            fg_hit = true;
            fg_is_view = true;
        } else if (g_live.call.lease.active && lease_key_eq(g_live.call.lease.key, ev.key)) {
            g_live.call.lease.returning = true;
            call_hit = true;
            call_is_open = live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE;
            call_gen = live_snap_locked()->call.generation;
            call_is_draining = g_live.call.lease_draining_rtc_gen != 0U &&
                               g_live.draining_rtc_gen == g_live.call.lease_draining_rtc_gen;
        }
        live_lock_release();

        if (fg_hit) {
            if (fg_is_view) live_sess_begin_view_teardown_owner();
            else if (fg_is_open) (void)live_sess_teardown_fg_activity_owner();
            else if (fg_is_draining) live_sess_arm_drain_retry_owner();
            else live_sess_lease_release_owner(&g_live.fg_lease);
        } else if (call_hit) {
            if (call_is_open) live_sess_finish_call_owner(call_gen, XIAOTAI_UI_LOCAL_HANGUP, true);
            else if (call_is_draining) live_sess_arm_drain_retry_owner();
            else live_sess_lease_release_owner(&g_live.call.lease);
        }
        break;
    }
    case XIAOTAI_LEASE_TIMED_OUT:
    case XIAOTAI_LEASE_CANCELED: {
        const bool timed_out = ev.change == XIAOTAI_LEASE_TIMED_OUT;
        bool fail_dial = false;
        uint64_t dial_gen = 0U;
        bool fail_answer = false;
        uint64_t ans_gen = 0U;

        live_lock_acquire();
        if (g_live.pending_fg.lease.active && lease_key_eq(g_live.pending_fg.lease.key, ev.key)) {
            xiaotai_live_wipe(&g_live.pending_fg, sizeof g_live.pending_fg);
            live_view_count_last_failures_locked();
            live_publish_locked();
        } else if (g_live.call.lease.active && !g_live.call.lease.granted &&
                   lease_key_eq(g_live.call.lease.key, ev.key)) {
            g_live.call.lease = (live_lease_t){0};
            if (g_live.call.pending_dial.active) {
                dial_gen = g_live.call.pending_dial.biz_gen;
                g_live.call.pending_dial = (live_pending_dial_t){0};
                fail_dial = true;
            } else if (g_live.call.handover_gen != 0U && live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING) {
                ans_gen = live_snap_locked()->call.generation;
                fail_answer = true;
            }
        }
        live_lock_release();

        if (fail_dial && dial_gen != 0U) {
            live_sess_publish_dial_failure(dial_gen);
        } else if (fail_answer && ans_gen != 0U) {
            live_sess_on_answer_lease_failed_owner(ans_gen, timed_out);
        }
        live_sess_schedule_passive_view_reconcile();
        break;
    }
    case XIAOTAI_LEASE_RECLAIMED: {
        /* 3-second timeout isolation: bits remain isolated in framework recovery
         * until actual teardown/drain completes, then live_sess_lease_release_owner()
         * explicitly confirms recovery via xiaotai_lease_confirm_recovery(). */
        bool fg_hit = false;
        bool fg_tearing = false;
        bool fg_view = false;
        bool fg_open = false;
        bool call_hit = false;
        bool call_tearing = false;
        bool call_open = false;
        uint64_t call_gen = 0U;

        live_lock_acquire();
        if (g_live.fg_lease.active && lease_key_eq(g_live.fg_lease.key, ev.key)) {
            g_live.fg_lease.reclaimed = true;
            g_live.fg_lease.returning = true;
            fg_hit = true;
            fg_view = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
                      g_live.view_closing || g_live.view_waiting_drain;
            fg_open = live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
                      live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
            fg_tearing = g_live.view_closing || g_live.view_waiting_drain ||
                         g_live.view_subscribing || g_live.view_unsubscribing ||
                         (g_live.fg_lease_draining_rtc_gen != 0U &&
                          g_live.draining_rtc_gen == g_live.fg_lease_draining_rtc_gen) ||
                         g_sess.view_starting != 0U;
        } else if (g_live.view_media_lease.active && lease_key_eq(g_live.view_media_lease.key, ev.key)) {
            g_live.view_media_lease.reclaimed = true;
            g_live.view_media_lease.returning = true;
            fg_hit = true;
            fg_view = true;
            fg_tearing = g_live.view_closing || g_live.view_waiting_drain ||
                         g_live.view_subscribing || g_live.view_unsubscribing ||
                         g_sess.view_starting != 0U;
        } else if (g_live.call.lease.active && lease_key_eq(g_live.call.lease.key, ev.key)) {
            g_live.call.lease.reclaimed = true;
            g_live.call.lease.returning = true;
            call_hit = true;
            call_open = live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE;
            call_gen = live_snap_locked()->call.generation;
            call_tearing = g_live.call.lease_draining_rtc_gen != 0U &&
                           g_live.draining_rtc_gen == g_live.call.lease_draining_rtc_gen;
        }
        live_lock_release();

        if (fg_hit) {
            if (!fg_tearing) {
                if (fg_view) live_sess_begin_view_teardown_owner();
                else if (fg_open) (void)live_sess_teardown_fg_activity_owner();
                else live_sess_lease_release_owner(&g_live.fg_lease);
            } else {
                live_sess_arm_drain_retry_owner();
            }
        } else if (call_hit) {
            if (!call_tearing) {
                if (call_open) live_sess_finish_call_owner(call_gen, XIAOTAI_UI_LOCAL_HANGUP, true);
                else live_sess_lease_release_owner(&g_live.call.lease);
            } else {
                live_sess_arm_drain_retry_owner();
            }
        }
        break;
    }
    case XIAOTAI_LEASE_RETURNED:
    case XIAOTAI_LEASE_RECOVERED: {
        bool retry_answer = false;
        bool check_sys = false;
        live_lock_acquire();
        retry_answer = !g_live.ai_io_stopping && g_live.call.lease_retry;
        check_sys = !g_live.ai_io_stopping && g_live.sys_pending != LIVE_SYS_PENDING_NONE;
        live_lock_release();
        if (retry_answer) live_sess_retry_answer_lease_owner();
        if (check_sys) live_sess_try_complete_pending_system_action_owner();
        if (!retry_answer && !check_sys) live_sess_schedule_passive_view_reconcile();
        break;
    }
    }

    live_sess_leave_operation();
}

/* ------------------------------------------- serialized async I/O worker */

/* Re-issue real RTC_IDLE drain from ai_io_worker after BUSINESS is released so
 * a hangup/cancel during rtc_subscribe_audio or rtc_send_command never leaves
 * the old RTC occupying the cloud_rtc slot. */
void live_sess_drain_cancelled_rtc_worker(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *cops,
                                          uint64_t rtc_gen)
{
    if (!cs || !cops || !cops->rtc_start || rtc_gen == 0U) return;
    const int64_t deadline = xiaotai_time_us() + 2000000LL;
    bool timer_requested = false;
    for (;;) {
        const xiaotai_err_t rtc_err = cops->rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_IDLE, rtc_gen);
        bool complete_handover = false;
        bool post_owner_drain = false;
        uint64_t hgen = 0U;
        bool stop_retry = false;
        bool arm_early = false;

        live_lock_acquire();
        if (rtc_err == XIAOTAI_OK) {
            if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            const bool owner_handoff_needed =
                (g_live.view_waiting_drain && g_live.fg_rtc_gen == rtc_gen) ||
                (g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == rtc_gen) ||
                (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == rtc_gen) ||
                (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == rtc_gen);
            if (owner_handoff_needed) {
                if (g_live.draining_rtc_gen == 0U) g_live.draining_rtc_gen = rtc_gen;
                post_owner_drain = !g_live.ai_io_stopping;
            } else if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
                complete_handover = answer_handover_ready_locked();
                hgen = g_live.call.handover_gen;
            }
            stop_retry = true;
        } else if (rtc_err != XIAOTAI_ERR_BUSY) {
            if (g_live.ai_cancel_drain_rtc_gen == rtc_gen) g_live.ai_cancel_drain_rtc_gen = 0U;
            const bool owner_handoff_needed =
                (g_live.view_waiting_drain && g_live.fg_rtc_gen == rtc_gen) ||
                (g_live.fg_lease.active && g_live.fg_lease_draining_rtc_gen == rtc_gen) ||
                (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen == rtc_gen) ||
                (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == rtc_gen);
            if (owner_handoff_needed) {
                if (g_live.draining_rtc_gen == 0U) g_live.draining_rtc_gen = rtc_gen;
                post_owner_drain = !g_live.ai_io_stopping;
            } else if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
            }
            if (g_live.call.handover_gen != 0U && rtc_err != XIAOTAI_ERR_INVALID_STATE) {
                g_live.call.handover_drain_err = rtc_err;
            }
            stop_retry = true;
        } else {
            if (g_live.draining_rtc_gen == 0U || g_live.draining_rtc_gen < rtc_gen) {
                g_live.draining_rtc_gen = rtc_gen;
                g_live.call.handover_drain_err = XIAOTAI_OK;
            }
            arm_early = !timer_requested && !g_live.ai_io_stopping && g_live.draining_rtc_gen == rtc_gen &&
                        g_live.drain_timer_id == 0U;
            stop_retry = g_live.ai_io_stopping || (g_live.draining_rtc_gen != rtc_gen);
        }
        live_lock_release();

        if (post_owner_drain) {
            live_sess_post_wire_drain_if_needed();
        } else if (complete_handover && hgen != 0U) {
            (void)xiaotai_live_complete_handover(hgen, XIAOTAI_OK);
        }
        if (stop_retry) return;
        if (arm_early) {
            timer_requested = true;
            live_sess_request_rtc_drain_retry(rtc_gen);
        }
        if (!live_sess_wait_progress(deadline, 20U)) {
            /* Re-verify owner drain timer is armed before exiting worker. */
            live_sess_request_rtc_drain_retry(rtc_gen);
            return;
        }
    }
}

void live_sess_post_op_drain_if_needed(xiaotai_cloud_service_session *cs, const xiaotai_live_cloud_ops_t *cops,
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
        live_sess_drain_cancelled_rtc_worker(cs, cops, drain_gen);
    }
}

static void execute_ai_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    switch (op->kind) {
    case LIVE_VIEW_SUBSCRIBE:
    case LIVE_VIEW_UNSUBSCRIBE:
        live_sess_view_exec_io_op(op);
        break;
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
    case LIVE_CALL_INPUTS:
        live_sess_inputs_worker(op);
        break;
#endif
#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
    case LIVE_LOCAL_MEDIA:
        live_watch_worker();
        break;
#endif
    case LIVE_CALL_INFO:
    case LIVE_CALL_SUBSCRIBE:
        live_sess_call_exec_io_op(op);
        break;
    case LIVE_ROOM_LEAVE:
    case LIVE_ROOM_COMMAND:
        live_sess_room_exec_io_op(op);
        break;
    case LIVE_AI_IO_CONNECT:
    case LIVE_AI_IO_HANDSHAKE:
    case LIVE_AI_IO_SEND_CMD:
    case LIVE_AI_IO_END_AND_STOP:
    case LIVE_AI_IO_TOOL_HANDOFF:
    case LIVE_CALL_DIAL:
    case LIVE_AI_IO_HANDOFF_ROOM:
        live_sess_ai_exec_io_op(op);
        break;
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
        live_ai_io_op_t *queued = g_live.ai_io_queue[g_live.ai_io_head];
        g_live.ai_io_queue[g_live.ai_io_head] = NULL;
        g_live.ai_io_head = (g_live.ai_io_head + 1U) % LIVE_AI_IO_CAP;
        --g_live.ai_io_count;
        const live_ai_io_kind_t kind = queued->kind;
        const bool wire =
#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
                          kind == LIVE_CALL_INPUTS ||
#endif
                          kind == LIVE_CALL_INFO || kind == LIVE_CALL_SUBSCRIBE || kind == LIVE_ROOM_COMMAND ||
                          kind == LIVE_ROOM_LEAVE || kind == LIVE_VIEW_SUBSCRIBE ||
                          kind == LIVE_VIEW_UNSUBSCRIBE || kind == LIVE_AI_IO_TOOL_HANDOFF ||
                          kind == LIVE_CALL_DIAL || kind == LIVE_AI_IO_HANDOFF_ROOM;
        if (wire) {
            ++g_sess.wire_depth;
            ++g_sess.view_depth;
        }
        live_lock_release();
        /* Keep the existing worker stack copy, not a seventh block during slow I/O. */
        op = *queued;
        free_ai_io(queued);
        execute_ai_io_op(&op);
        if (wire) {
            live_lock_acquire();
            --g_sess.wire_depth;
            live_sess_leave_view_locked();
            live_lock_release();
        }
        xiaotai_live_wipe(&op, sizeof op);
    }
    live_sess_notify_progress();
    xiaotai_task_exit();
}

xiaotai_err_t live_sess_enqueue_ai_io(const live_ai_io_op_t *op)
{
    if (!op) return XIAOTAI_ERR_INVALID_ARG;
    ensure_progress_signal();

    live_lock_acquire();
    if (g_live.ai_io_stopping) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (g_live.ai_io_starting || g_live.ai_io_count + g_live.ai_io_reserving >= LIVE_AI_IO_CAP) {
        live_lock_release();
        return XIAOTAI_ERR_BUSY;
    }
    /* Reserve capacity and keep reset from crossing this unlocked allocation. */
    ++g_live.ai_io_reserving;
    live_lock_release();
    live_ai_io_op_t *queued = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof *queued);
    if (queued) *queued = *op;

    live_lock_acquire();
    if (g_live.ai_io_stopping || g_live.ai_io_starting || !queued) {
        const xiaotai_err_t err = g_live.ai_io_stopping ? XIAOTAI_ERR_INVALID_STATE :
                                  g_live.ai_io_starting ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_NO_MEM;
        live_lock_release();
        free_ai_io(queued);
        live_lock_acquire();
        --g_live.ai_io_reserving;
        live_lock_release();
        return err;
    }
    --g_live.ai_io_reserving;
    const size_t tail = (g_live.ai_io_head + g_live.ai_io_count) % LIVE_AI_IO_CAP;
    g_live.ai_io_queue[tail] = queued;
    ++g_live.ai_io_count;
    if (g_live.ai_io_running) {
        live_lock_release();
        return XIAOTAI_OK;
    }
    /* No other producer may rely on this worker until creation succeeds. */
    g_live.ai_io_starting = true;
    g_live.ai_io_running = true;
    live_lock_release();

    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "live_ai_io",
        .entry = ai_io_worker,
        .arg = NULL,
        .stack_bytes = xiaotai_mem_has_external() ? LIVE_AI_IO_STACK_BYTES_EXTERNAL : LIVE_AI_IO_STACK_BYTES,
        .stack = XIAOTAI_MEM_BULK,
        .priority = LIVE_AI_IO_PRIORITY,
        .core = XIAOTAI_CORE_ANY,
    };
    const xiaotai_err_t err = xiaotai_task_create(&cfg, &task);
    if (err != XIAOTAI_OK) {
        live_lock_acquire();
        g_live.ai_io_running = false;
        /* The only entry is ours, unless reset already detached it. */
        queued = g_live.ai_io_queue[tail];
        g_live.ai_io_queue[tail] = NULL;
        g_live.ai_io_count = 0U;
        live_lock_release();
        free_ai_io(queued);
    }
    live_lock_acquire();
    g_live.ai_io_starting = false;
    live_lock_release();
    if (err != XIAOTAI_OK) live_sess_notify_progress();
    return err;
}

/* ------------------------------------------- owner dispatch & events */

void live_sess_dispatch_request_impl(const xiaotai_ui_request_t *req, bool external)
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
    live_sess_flush_pending_ai_fail_owner();
    live_sess_flush_pending_ai_handoff_owner();
    live_sess_flush_pending_ai_handoff_target_owner();
    live_sess_flush_pending_view_io_owner();
    if (!req) return;
    /* Recheck origin gate on owner dispatch (defense in depth). */
    if (external && (req->action == XIAOTAI_UI_BIND_CONFIRM ||
                     req->action == XIAOTAI_UI_BIND_RETRY ||
                     req->action == XIAOTAI_UI_BIND_CANCEL ||
                     req->action == XIAOTAI_UI_BIND_REPLAY_CODE ||
                     req->action == XIAOTAI_UI_REPROVISION ||
                     req->action == XIAOTAI_UI_FACTORY_RESET)) {
        return;
    }
    if (live_sess_hold_start_owner(req, external)) return;

    switch (req->action) {
    case XIAOTAI_UI_AI_START: {
        live_lock_acquire();
        const bool busy = live_sess_system_busy_locked() || live_snap_locked()->mic_muted != 0U;
        if (g_live.ai_handoff_wait_drain) live_sess_clear_ai_handoff_locked();
        live_lock_release();
        if (!busy) live_sess_start_ai_owner();
        break;
    }
    case XIAOTAI_UI_AI_SUBMIT:
        live_sess_ai_submit_action_owner(req->generation);
        break;
    case XIAOTAI_UI_AI_STOP:
        live_sess_ai_stop_action_owner(req->generation);
        break;
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        live_lock_acquire();
        if (g_live.ai_handoff_wait_drain) live_sess_clear_ai_handoff_locked();
        live_lock_release();
        live_sess_start_dial_owner(req->generation, req->value, req->action);
        break;
    case XIAOTAI_UI_ROOM_SYNC:
        live_sess_sync_assignment(0);
        break;
    case XIAOTAI_UI_ROOM_JOIN:
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
    case XIAOTAI_UI_ROOM_CREATE_OPEN:
    case XIAOTAI_UI_ROOM_CREATE_PROTECTED: {
        live_room_start_mode_t rmode = LIVE_ROOM_START_ASSIGNED_OR_CREATE;
        if (req->action == XIAOTAI_UI_ROOM_JOIN_ASSIGNED) rmode = LIVE_ROOM_START_ASSIGNED_ONLY;
        else if (req->action == XIAOTAI_UI_ROOM_JOIN_INVITE) rmode = LIVE_ROOM_START_INVITE;
        else if (req->action == XIAOTAI_UI_ROOM_CREATE_OPEN) rmode = LIVE_ROOM_START_CREATE_OPEN;
        else if (req->action == XIAOTAI_UI_ROOM_CREATE_PROTECTED) rmode = LIVE_ROOM_START_CREATE_PROTECTED;
        live_lock_acquire();
        if (g_live.ai_handoff_wait_drain) live_sess_clear_ai_handoff_locked();
        live_lock_release();
        const xiaotai_ui_room_invite_t *inv_ptr =
            (req->action == XIAOTAI_UI_ROOM_JOIN_INVITE || req->action == XIAOTAI_UI_ROOM_CREATE_PROTECTED)
                ? &req->invite
                : NULL;
        live_sess_start_room_owner(inv_ptr, rmode);
        break;
    }
    case XIAOTAI_UI_ANSWER:
        live_sess_start_answer_owner(req->generation);
        break;
    case XIAOTAI_UI_REJECT:
        live_sess_call_reject_action_owner(req->generation);
        break;
    case XIAOTAI_UI_HANGUP:
        live_sess_call_hangup_action_owner(req->generation);
        break;
    case XIAOTAI_UI_CALL_MIC_TOGGLE:
        live_sess_call_mic_toggle_action_owner(req->generation);
        break;
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
        live_sess_call_camera_toggle_action_owner(req->generation);
        break;
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
        live_sess_call_video_rotate_action_owner(req->generation);
        break;
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN:
        live_sess_room_ptt_action_owner(req->generation, req->action == XIAOTAI_UI_ROOM_TALK);
        break;
    case XIAOTAI_UI_ROOM_LEAVE:
        live_sess_room_leave_action_owner(req->generation);
        break;
    case XIAOTAI_UI_ROOM_DISCONNECT:
        live_sess_room_disconnect_action_owner(req->generation);
        break;
    case XIAOTAI_UI_VIEW_OPEN: {
        live_lock_acquire();
        const bool view_busy = live_sess_system_busy_locked();
        live_lock_release();
        if (!view_busy) live_sess_start_view_owner();
        break;
    }
    case XIAOTAI_UI_VIEW_CLOSE: {
        bool match = false;
        live_lock_acquire();
        if (live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE &&
            live_snap_locked()->view.generation == req->generation &&
            !g_live.view_closing && !g_live.view_waiting_drain) {
            match = true;
        }
        live_lock_release();
        if (match) live_sess_begin_view_teardown_owner();
        else live_diag_count_stale();
        break;
    }
    case XIAOTAI_UI_VIEW_TALKBACK_STOP:
        live_sess_view_talkback_stop_action_owner(req->generation);
        break;
    case XIAOTAI_UI_SET_OUTPUT: {
        const unsigned pct = req->value > 100U ? 100U : req->value;
        const bool muted = req->muted != 0U;
        (void)live_apply_output_owner(pct, muted);
        break;
    }
    case XIAOTAI_UI_SETTING_SET: {
        const xiaotai_ui_setting_key_t key = (xiaotai_ui_setting_key_t)req->muted;
        const uint16_t val = req->value;
        xiaotai_live_system_hooks_t shooks = {0};
        bool applied = false;
        bool apply_output = false;
        unsigned out_vol = 60U;
        bool out_muted = false;
        live_lock_acquire();
        const bool supported = key > 0 && key <= XIAOTAI_UI_SETTING_WAKE_SENSITIVITY &&
                               (live_view_locked()->settings_view.supported_mask & (UINT32_C(1) << key)) != 0U;
        if (!live_sess_system_busy_locked() && supported) {
            applied = true;
            shooks = g_live.system_hooks;
            switch (key) {
            case XIAOTAI_UI_SETTING_VOLUME:
                apply_output = true;
                out_vol = val;
                out_muted = live_snap_locked()->muted != 0U;
                break;
            case XIAOTAI_UI_SETTING_SPEAKER_ENABLED:
                apply_output = true;
                out_vol = live_snap_locked()->volume_percent;
                out_muted = val == 0U;
                break;
            default:
                live_view_setting_locked(key, val);
                break;
            }
            if (!apply_output) live_publish_locked();
        }
        live_lock_release();
        if (apply_output) applied = live_apply_output_owner(out_vol, out_muted);
        if (applied && shooks.on_setting_changed) {
            (void)shooks.on_setting_changed(key, val, shooks.ctx);
        }
        break;
    }
    case XIAOTAI_UI_CONTACTS_REFRESH: {
        xiaotai_live_system_hooks_t shooks = {0};
        live_lock_acquire();
        if (!live_sess_system_busy_locked()) shooks = g_live.system_hooks;
        live_lock_release();
        if (shooks.contacts_refresh) {
            (void)shooks.contacts_refresh(shooks.ctx);
        }
        break;
    }
    case XIAOTAI_UI_BIND_CONFIRM:
    case XIAOTAI_UI_BIND_RETRY:
    case XIAOTAI_UI_BIND_CANCEL:
    case XIAOTAI_UI_BIND_REPLAY_CODE: {
        xiaotai_live_bind_hooks_t hooks = {0};
        live_lock_acquire();
        hooks = g_live.bind_hooks;
        live_lock_release();
        if (hooks.on_action) {
            (void)hooks.on_action(req->action, req->generation, external, hooks.ctx);
        }
        break;
    }
    case XIAOTAI_UI_REPROVISION: {
        bool accepted = false;
        bool has_fg = false;
        bool has_view = false;
        live_lock_acquire();
        if (!g_live.system_resetting && !g_live.reprovision_in_progress &&
            g_live.sys_pending == LIVE_SYS_PENDING_NONE && !g_live.ai_io_stopping &&
            live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE && g_live.system_hooks.reprovision != NULL) {
            accepted = true;
            g_live.reprovision_in_progress = true;
            g_live.sys_pending = LIVE_SYS_PENDING_REPROVISION;
            g_live.sys_pending_deadline_us = xiaotai_time_us() + (int64_t)LIVE_SYS_DRAIN_TIMEOUT_MS * 1000LL;
            live_sess_clear_ai_handoff_locked();
            live_sess_cancel_passive_view_timer_locked();
            /* Include passive/closing/draining view so its lease is NEVER prematurely returned! */
            has_view = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
                       g_live.view_closing || g_live.view_waiting_drain;
            has_fg = !has_view && (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
                                   live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
                                   g_live.fg_lease.active);
            live_publish_locked();
        }
        live_lock_release();
        if (!accepted) {
            live_diag_count_stale();
            break;
        }
        live_sess_cancel_pending_fg_owner(false);
        live_sess_cancel_pending_dial_owner(false);
        if (has_view) live_sess_begin_view_teardown_owner();
        else if (has_fg) (void)live_sess_teardown_fg_activity_owner();
        live_sess_try_complete_pending_system_action_owner();
        break;
    }
    case XIAOTAI_UI_FACTORY_RESET: {
        bool accepted = false;
        uint8_t call_state = XIAOTAI_UI_CALL_IDLE;
        uint64_t call_gen = 0U;
        bool has_fg = false;
        bool has_view = false;
        live_lock_acquire();
        if (!g_live.system_resetting && g_live.sys_pending != LIVE_SYS_PENDING_FACTORY_RESET &&
            !g_live.ai_io_stopping && g_live.system_hooks.factory_reset != NULL) {
            accepted = true;
            g_live.system_resetting = true;
            g_live.reprovision_in_progress = false;
            g_live.sys_pending = LIVE_SYS_PENDING_FACTORY_RESET;
            g_live.sys_pending_deadline_us = xiaotai_time_us() + (int64_t)LIVE_SYS_DRAIN_TIMEOUT_MS * 1000LL;
            live_sess_clear_ai_handoff_locked();
            live_sess_cancel_passive_view_timer_locked();
            call_state = live_snap_locked()->call.state;
            call_gen = live_snap_locked()->call.generation;
            /* Include passive/closing/draining view so its lease is NEVER prematurely returned! */
            has_view = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || g_live.view_passive ||
                       g_live.view_closing || g_live.view_waiting_drain;
            has_fg = !has_view && (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
                                   live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
                                   g_live.fg_lease.active);
            live_publish_locked();
        }
        live_lock_release();
        if (!accepted) {
            live_diag_count_stale();
            break;
        }
        live_sess_cancel_pending_fg_owner(false);
        live_sess_cancel_pending_dial_owner(false);
        if (call_state == XIAOTAI_UI_CALL_RINGING) live_sess_call_reject_action_owner(call_gen);
        else if (call_state != XIAOTAI_UI_CALL_IDLE) live_sess_call_hangup_action_owner(call_gen);
        if (has_view) live_sess_begin_view_teardown_owner();
        else if (has_fg) (void)live_sess_teardown_fg_activity_owner();
        live_sess_try_complete_pending_system_action_owner();
        break;
    }
    }
}

void live_session_dispatch_request(const xiaotai_ui_request_t *req, bool external)
{
    /* View startup owns its own outer admission check and rejects nesting. */
    if (req && req->action == XIAOTAI_UI_VIEW_OPEN) {
        live_sess_dispatch_request_impl(req, external);
        return;
    }
    if (!live_sess_enter_operation()) return;
    live_sess_dispatch_request_impl(req, external);
    live_sess_leave_operation();
}

static void live_session_on_rtc_event_impl(const xiaotai_cloud_service_rtc_event *ev)
{
    if (ev && ev->generation != 0U &&
        (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED)) {
        live_lock_acquire();
        if (g_live.fg_rtc_gen == ev->generation &&
            (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING || g_live.ai_handoff_pending)) {
            g_live.ai_handoff_remote_ended = true;
            g_live.ai_handoff_remote_end_rtc_gen = ev->generation;
        }
        live_lock_release();
    }
    live_sess_flush_pending_ai_fail_owner();
    live_sess_flush_pending_ai_handoff_owner();
    live_sess_flush_pending_ai_handoff_target_owner();
    live_sess_flush_pending_view_io_owner();
    if (!ev || ev->generation == 0U) {
        live_diag_count_stale();
        return;
    }

    live_lock_acquire();
    /* P0-1: Handle completion of an asynchronous old RTC drain (CLOSED). */
    if (ev->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED &&
        ((g_live.draining_rtc_gen != 0U && g_live.draining_rtc_gen == ev->generation) ||
         (g_live.view_waiting_drain && g_live.fg_rtc_gen == ev->generation))) {
        if (!g_live.ai_io_stopping && g_live.ai_end_stop_rtc_gen == ev->generation) {
            live_lock_release();
            return;
        }
        const bool finish_view = g_live.view_waiting_drain && g_live.fg_rtc_gen == ev->generation;
        const bool release_fg = !finish_view && g_live.fg_lease.active &&
                                g_live.fg_lease_draining_rtc_gen == ev->generation;
        const bool release_call = !finish_view && g_live.call.lease.active &&
                                  g_live.call.lease_draining_rtc_gen == ev->generation;
        const bool answer_priority = !finish_view &&
                                     answer_handover_ready_locked();
        if (answer_priority && g_live.ai_handoff_wait_drain) {
            live_sess_clear_ai_handoff_locked();
        }
        const bool wait_ai_handoff = !finish_view && !answer_priority && !g_live.ai_io_stopping &&
                                     g_live.ai_handoff_wait_drain &&
                                     g_live.ai_handoff.rtc_gen == ev->generation;
        const bool retry_answer = !finish_view && g_live.call.lease_retry;
        const bool check_sys = !finish_view && !g_live.ai_io_stopping && g_live.sys_pending != LIVE_SYS_PENDING_NONE;
        if (!finish_view && !wait_ai_handoff) {
            g_live.draining_rtc_gen = 0U;
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
        }
        const uint64_t hgen = g_live.call.handover_gen;
        const xiaotai_err_t hres = (ev->result == XIAOTAI_OK) ? XIAOTAI_OK : ev->result;
        live_lock_release();
        if (finish_view) {
            /* Confirm backend slot is actually free before confirming lease return;
             * if still transiently BUSY, keep waiting on the bounded 80ms drain retry timer. */
            const xiaotai_err_t probe = live_sess_stop_cloud_rtc(ev->generation);
            if (probe == XIAOTAI_ERR_BUSY) {
                live_lock_acquire();
                if (!g_live.ai_io_stopping && g_live.view_waiting_drain && g_live.fg_rtc_gen == ev->generation) {
                    g_live.draining_rtc_gen = ev->generation;
                }
                live_lock_release();
                live_sess_arm_drain_retry_owner();
                return;
            }
            live_sess_complete_view_drain_owner(ev->generation, hres);
        } else if (wait_ai_handoff) {
            const xiaotai_err_t probe = live_sess_stop_cloud_rtc(ev->generation);
            if (probe == XIAOTAI_ERR_BUSY) {
                live_lock_acquire();
                if (!g_live.ai_io_stopping && g_live.ai_handoff_wait_drain &&
                    g_live.ai_handoff.rtc_gen == ev->generation) {
                    g_live.draining_rtc_gen = ev->generation;
                }
                live_lock_release();
                live_sess_arm_drain_retry_owner();
                return;
            }
            live_ai_handoff_t handoff = {0};
            bool fire = false;
            bool complete_ans = false;
            bool need_retry_ans = false;
            uint64_t ans_gen = 0U;
            live_lock_acquire();
            if (g_live.draining_rtc_gen == ev->generation) {
                g_live.draining_rtc_gen = 0U;
                live_sess_cancel_rtc_drain_timer_if_idle_locked();
            }
            if (!g_live.ai_io_stopping && g_live.call.handover_gen != 0U && !g_live.call.handover_defer &&
                live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING &&
                g_live.call.handover_gen == live_snap_locked()->call.generation) {
                live_sess_clear_ai_handoff_locked();
                if (g_live.call.lease.active && g_live.call.lease.granted) {
                    complete_ans = true;
                    ans_gen = g_live.call.handover_gen;
                } else {
                    need_retry_ans = true;
                }
            } else if (g_live.ai_handoff_wait_drain && g_live.ai_handoff.rtc_gen == ev->generation) {
                if (!g_live.ai_io_stopping && g_live.cloud_online &&
                    g_live.online_gen == g_live.ai_handoff.online_gen &&
                    live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
                    (probe == XIAOTAI_OK || probe == XIAOTAI_ERR_INVALID_STATE)) {
                    handoff = g_live.ai_handoff;
                    fire = true;
                }
                live_sess_clear_ai_handoff_locked();
            }
            live_lock_release();
            if (release_fg) live_sess_lease_release_owner(&g_live.fg_lease);
            if (complete_ans && ans_gen != 0U) {
                live_session_on_handover_complete(ans_gen, hres);
            } else if (need_retry_ans || retry_answer) {
                live_sess_retry_answer_lease_owner();
            } else if (fire) {
                live_sess_execute_ai_handoff_target_owner(&handoff);
                xiaotai_live_wipe(&handoff, sizeof handoff);
            }
            if (check_sys) live_sess_try_complete_pending_system_action_owner();
        } else {
            if (release_fg) live_sess_lease_release_owner(&g_live.fg_lease);
            if (release_call) live_sess_lease_release_owner(&g_live.call.lease);
            if (answer_priority) {
                live_session_on_handover_complete(hgen, hres);
            } else if (retry_answer) {
                live_sess_retry_answer_lease_owner();
            }
            if (check_sys) live_sess_try_complete_pending_system_action_owner();
        }
        return;
    }

    if (live_sess_call_on_rtc_event_locked(ev)) return;
    if (live_sess_ai_on_rtc_event_locked(ev)) return;
    if (live_sess_room_on_rtc_event_locked(ev)) return;
    if (live_sess_view_on_rtc_event_locked(ev)) return;

    live_lock_release();
    live_diag_count_stale();
}

void live_session_on_rtc_event(const xiaotai_cloud_service_rtc_event *ev)
{
    if (!live_sess_enter_operation()) return;
    live_session_on_rtc_event_impl(ev);
    live_sess_leave_operation();
}

/* Framework subscribers run on the business owner. Only AI still uses raw commands. */
void live_session_on_rtc_signal(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    xiaotai_cloud_service_rtc_signal signal;
    if (!event || !event->data || event->size != sizeof signal) return;
    memcpy(&signal, event->data, sizeof signal);
    if (!signal.generation) return;
    if (signal.kind == XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED) {
        if (!signal.result && memchr(signal.room_id, 0, sizeof signal.room_id))
            live_sess_call_on_rtc_signal(&signal);
    } else if (signal.kind == XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT ||
               signal.kind == XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT ||
               signal.kind == XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED) {
        live_sess_room_on_rtc_signal(&signal);
    }
}

void live_session_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
    live_sess_flush_pending_ai_fail_owner();
    live_sess_flush_pending_ai_handoff_owner();
    live_sess_flush_pending_ai_handoff_target_owner();
    live_sess_flush_pending_view_io_owner();
    if (!ev || ev->generation == 0U) {
        live_diag_count_stale();
        return;
    }
    if (!xiaotai_ai_wire_is_command(ev->word)) {
        return;
    }
    live_sess_ai_on_rtc_command(ev);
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
            (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING || g_live.ai_handoff_pending)) {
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
    live_sess_handover_msg_t *msg =
        (live_sess_handover_msg_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*msg));
    if (!msg) return XIAOTAI_ERR_NO_MEM;
    msg->generation = generation;
    msg->result = result;
    const xiaotai_err_t err = xiaotai_run(live_sess_handover_complete_job, msg);
    if (err != XIAOTAI_OK) xiaotai_mem_free(msg);
    return err;
}
