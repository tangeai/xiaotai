// SPDX-License-Identifier: MIT
#include "live_local_runtime.h"
#include "live_ota.h"

#include <string.h>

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

void live_session_reset_timers_locked(void)
{
    live_opening_reset_locked();
    live_sess_cancel_waiting_locked();
    live_sess_cancel_call_timers_locked();
    live_sess_cancel_room_timer_locked();
    live_sess_cancel_ai_connect_timer_locked();
    live_sess_cancel_ai_handshake_timer_locked();
    live_sess_cancel_passive_view_timer_locked();
    live_sess_cancel_rtc_drain_timer_locked();
    live_sess_cancel_sys_pending_timer_locked();
}

xiaotai_err_t xiaotai_live_wait_workers_idle(uint32_t timeout_ms)
{
    ensure_progress_signal();
    const int64_t deadline = xiaotai_time_us() + (int64_t)timeout_ms * 1000LL;
    for (;;) {
        live_lock_acquire();
        const bool retiring = g_live_variant.account == ACCOUNT_REVOKED && !g_live.ai.io_stopping &&
            (g_sess.view_depth || live_sess_session_open_locked() || live_sess_has_pending_view_io_locked() ||
             g_live.ai.target != AI_EMPTY || ai_result_pending(g_live.ai.reply) || g_live.ai.failure != AI_FAIL_NONE ||
             g_live.draining_rtc_gen || g_sess.cancel_pending.attempt || live_sess_has_voip_rejection_locked() ||
             live_sess_has_pending_room_drain_locked() || g_live.call.notice_count || live_watch_owned_locked() ||
             live_ota_borrowed_locked());
        /* With admission sealed the owner retry timer is gone. The reset
         * barrier must also cover queued notices awaiting a worker stack. */
        const bool drain = g_live.ai.io_stopping && g_live.call.notice_count != 0U;
#ifdef XT_LIVE_WAKE
        const bool watch = !g_live.ai.io_stopping && (live_watch_owned_locked() || g_sess.view_depth) &&
                           (g_live_variant.local_stopping || g_live_variant.account == ACCOUNT_REVOKED);
#else
        const bool watch = false;
#endif
        const bool running = watch || retiring || drain || g_live.ai.io_reserving || g_live.ai.worker != AI_STOPPED ||
                             live_sess_call_notice_thread_locked();
        live_lock_release();
        if (!running && live_local_sound_idle()) return XIAOTAI_OK;
        if (watch) live_local_tick();
        if (drain) live_sess_start_call_notices();
        if (!timeout_ms || xiaotai_time_us() >= deadline) return XIAOTAI_ERR_BUSY;
        if (!live_sess_wait_progress(deadline, 50U) && !atomic_load(&s_progress_ready))
            return XIAOTAI_ERR_BUSY;
    }
}

static bool drain_view_for_reset(void);
static bool drain_pending_cloud_for_reset(void);

void xiaotai_live_reset(void)
{
    live_lock_ensure();
    live_lock_acquire();
    g_live.ai.io_stopping = true; /* seal admission before dropping the lock */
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
         * retire its binding on return. Join both HTTP lanes first. */
        live_sess_join_notice_workers();
        XIAOTAI_LOGW(LIVE_TAG, "reset timed out, retaining sealed session");
        return;
    }
    live_lock_acquire();
    live_session_reset_timers_locked();
    xiaotai_mem_free(g_live.room.members);
    live_view_reset_locked();
    xiaotai_live_wipe(&g_live_variant, sizeof g_live_variant);
    /* A pre-reset snapshot or refresh ticket must never select a new book. */
    const uint64_t next_gen = g_live.next_gen;
    xiaotai_live_wipe(&g_live, sizeof g_live);
    g_live.next_gen = next_gen;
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
        g_live.view.reconcile_needed && g_live.registered && !g_live.ai.io_stopping &&
        xiaotai_framework_active()) {
        live_lock_release();
        live_sess_schedule_passive_view_reconcile();
        live_lock_acquire();
    }
}

bool live_sess_enter_operation(void)
{
    live_lock_acquire();
    const bool admitted = g_live.registered && !g_live.ai.io_stopping;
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
    live_local_sound_pause();
    live_lock_acquire();
#ifdef XT_LIVE_WAKE
    /* Seal the poll before dropping any queued work. Timer cancellation is
     * owner-only, so retain its ID for the owner fence on foreign resets. */
    if (g_live_variant.wake_timer) {
        if (xiaotai_on_owner()) {
            xiaotai_timer_cancel(g_live_variant.wake_timer);
            live_watch_reset_owner();
        } else {
            g_live_variant.wake_cancel = g_live_variant.wake_timer;
        }
        g_live_variant.wake_timer = 0;
    }
#endif
    live_opening_reset_locked();
    live_sess_cancel_ai_connect_timer_locked();
    live_sess_cancel_ai_handshake_timer_locked();
    live_sess_cancel_passive_view_timer_locked();
    live_sess_cancel_rtc_drain_timer_locked();
    live_sess_cancel_sys_pending_timer_locked();
    g_live.sys_pending = SYS_IDLE;
    g_live.view.backoff_on_drain = false;
    g_live.view.reconcile_needed = false;
    g_live.view.passive_backoff_online_gen = 0U;
    g_live.view.passive_retry_count = 0U;
    g_live.ai.failure = AI_FAIL_NONE;
    live_sess_clear_ai_handoff_locked();
    /* The worker may have published a room just before admission closed.
     * Its queued owner completion can no longer consume it. */
    if (ai_result_pending(g_live.ai.target) && g_live.ai.handoff_target_kind == LIVE_AI_HANDOFF_DEVICE_CALL &&
        !g_live.ai.handoff_target_err)
        live_sess_cancel_late_dial_locked(g_live.ai.handoff_target_online_gen, g_live.ai.handoff_target_biz_gen,
                                          g_live.ai.handoff_target_call_room);
    live_sess_clear_ai_handoff_target_locked();
    g_live.ai.cancel_drain_rtc_gen = 0U;
    g_live.ai.end_stop_rtc_gen = 0U;
    g_live.call.lease_retry = false;
    g_live.call.access_retry_gen = 0U;
    memset(g_live.busy, 0, sizeof g_live.busy);
    live_ai_io_op_t *pending[LIVE_AI_IO_CAP];
    const size_t count = g_live.ai.io_count;
    for (size_t i = 0U; i < count; ++i) {
        const size_t idx = (g_live.ai.io_head + i) % LIVE_AI_IO_CAP;
        pending[i] = g_live.ai.io_queue[idx];
        g_live.ai.io_queue[idx] = NULL;
        if (pending[i]->kind == LIVE_VIEW_SUBSCRIBE || pending[i]->kind == LIVE_VIEW_UNSUBSCRIBE) {
            g_live.view.io = VIEW_IO_IDLE;
        }
    }
    g_live.ai.io_head = 0U;
    g_live.ai.io_count = 0U;
    live_lock_release();
    for (size_t i = 0U; i < count; ++i) free_ai_io(pending[i]);
    const bool drained = drain_view_for_reset();
    /* A failed owner fence closes admission immediately. The caller still
     * joins both lanes before the borrowed session can be retired. */
    live_lock_acquire();
    if (!drained || !g_live_variant.notice_stop_us)
        g_live_variant.notice_stop_us = xiaotai_time_us() + (drained ? 500000LL : 0);
    live_lock_release();
    live_sess_notify_progress();
    if (!drained) return false;
    /* Never wipe g_live or drain cloud while an in-flight async worker holds
     * BUSINESS or references g_live/cloud_session. */
    if (xiaotai_live_wait_workers_idle(20000U) != XIAOTAI_OK) return false;
#ifndef XT_LIVE_WAKE
    live_watch_quiesced();
#endif
    return drain_pending_cloud_for_reset();
}

/* Under live_lock. A failed fence rearms only guide cleanup, never the
 * rest of teardown. Keep at most one retry in the owner queue. */
static int64_t guide_retry_at;

static void cancel_guide_for_reset(void *ctx)
{
    (void)ctx;
    live_lock_acquire();
    if (!g_live.ai.io_stopping) {
        live_lock_release();
        return;
    }
    ++g_sess.view_depth;
    if (!xiaotai_on_owner()) {
        /* Once stopped, the assembly owns final media cleanup. */
        g_live.guide_request = g_sess.guide_retiring = 0;
    }
    live_lock_release();
    const live_guide_stop_t stop = live_guide_cancel_owner();
    live_lock_acquire();
    guide_retry_at = stop == GUIDE_PENDING ? xiaotai_time_us() + 50000 : 0;
    live_sess_leave_view_locked();
    live_lock_release();
}

/* No caller-owned pointer is queued. Only the owner can return the lease.
 * If the framework has stopped, it already discarded the lease. */
static void close_view_for_reset(void *ctx)
{
    (void)ctx;
    live_lock_acquire();
#ifdef XT_LIVE_WAKE
    if (!g_live.ai.io_stopping) {
        live_lock_release();
        return;
    }
    if (g_live_variant.wake_cancel) {
        xiaotai_timer_cancel(g_live_variant.wake_cancel);
        g_live_variant.wake_cancel = 0;
    }
#endif
    /* An AI dial awaiting READY owns the backend needed to reject a ringing call. */
    const bool close_view = g_live.ai.io_stopping &&
        (live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) ||
         g_live.view.close != VIEW_OPEN);
    const bool close_other = g_live.ai.io_stopping && !close_view && live_sess_foreground_open_locked();
    const uint64_t call = g_live.ai.io_stopping && live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE
                              ? live_snap_locked()->call.generation : 0;
    ++g_sess.view_depth;
    live_lock_release();
#ifdef XT_LIVE_WAKE
    live_watch_reset_owner();
    live_watch_quiesced();
#endif
    cancel_guide_for_reset(NULL);
    live_ring_stop_owner();
    live_sess_cancel_pending_fg_owner(false);
    live_sess_cancel_pending_dial_owner(false);
    if (close_view) live_sess_begin_view_teardown_owner();
    if (close_other) (void)live_sess_teardown_fg_activity_owner();
    if (call) live_sess_finish_call_owner(call, XIAOTAI_UI_LOCAL_HANGUP, true);
    /* Guarantee zero leaked/reclaimed leases after synchronous teardown. */
    live_sess_lease_release_owner(&g_live.fg_lease);
    live_sess_lease_release_owner(&g_live.view.media_lease);
    live_sess_lease_release_owner(&g_live.call.lease);
    live_lock_acquire();
#ifdef XT_LIVE_WAKE
    if (live_watch_owned_locked()) guide_retry_at = xiaotai_time_us() + 50000;
#endif
    live_sess_leave_view_locked();
    live_lock_release();
}

static bool drain_view_for_reset(void)
{
    const int64_t deadline = xiaotai_time_us() + 20000000LL;
    bool queued = false;
    do {
        live_lock_acquire();
        bool busy = g_sess.view_depth != 0U;
#ifdef XT_LIVE_WAKE
        /* Admission is sealed. An already dequeued open/close still owns
         * path.job until the worker exits, including a canceled open. */
        const bool watch = live_watch_owned_locked();
        busy |= watch && g_live.ai.worker != AI_STOPPED;
        if (!busy && watch && guide_retry_at && xiaotai_time_us() >= guide_retry_at) {
            guide_retry_at = 0;
            queued = false;
        }
#endif
        const bool guide = g_live.guide_request || g_sess.guide_retiring;
        const bool session = live_sess_session_open_locked();
        const bool retry = !busy && guide && guide_retry_at && xiaotai_time_us() >= guide_retry_at;
        if (retry) guide_retry_at = 0;
        live_lock_release();
        if (busy) continue;
        if (!guide && !session) return true;
        if (!xiaotai_framework_active() || (xiaotai_on_owner() && (!queued || session))) {
            close_view_for_reset(NULL);
            queued = true;
        } else if (!queued) {
            queued = live_sess_post_until(close_view_for_reset, NULL, deadline, NULL, NULL) == XIAOTAI_OK;
        } else if (retry) {
            if (xiaotai_on_owner()) cancel_guide_for_reset(NULL);
            else if (live_sess_post_until(cancel_guide_for_reset, NULL, deadline, NULL, NULL))
                queued = false;
        }
    } while (live_sess_wait_progress(deadline, 50U));
    live_lock_acquire();
    const bool closed = !g_sess.view_depth && !g_live.guide_request && !g_sess.guide_retiring &&
                        !live_sess_session_open_locked();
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

static void execute_ai_io_op(live_ai_io_op_t *op)
{
    if (!op) return;
    switch (op->kind) {
#if XIAOTAI_FEATURE_LIVE_VIEW
    case LIVE_VIEW_SUBSCRIBE:
    case LIVE_VIEW_UNSUBSCRIBE:
        live_sess_view_exec_io_op(op);
        break;
#endif

    case LIVE_CALL_INPUTS:
        live_sess_inputs_worker(op);
        break;
    case LIVE_LOCAL_MEDIA:
        live_watch_worker();
        break;
#if CORE_ANY_CALL
    case LIVE_CALL_INFO:
    case LIVE_CALL_SUBSCRIBE:
        live_sess_call_exec_io_op(op);
        break;
#endif
#if XIAOTAI_FEATURE_ROOM
    case LIVE_ROOM_LEAVE:
    case LIVE_ROOM_COMMAND:
        live_sess_run_room_worker(op);
        break;
#endif

    case LIVE_AI_IO_CONNECT:
    case LIVE_AI_IO_HANDSHAKE:
    case LIVE_AI_IO_INTERRUPT:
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
        if (g_live.ai.io_stopping || g_live.ai.io_count == 0U) {
            g_live.ai.worker = worker_exit(g_live.ai.worker);
            live_lock_release();
            break;
        }
        live_ai_io_op_t *queued = g_live.ai.io_queue[g_live.ai.io_head];
        g_live.ai.io_queue[g_live.ai.io_head] = NULL;
        g_live.ai.io_head = (g_live.ai.io_head + 1U) % LIVE_AI_IO_CAP;
        --g_live.ai.io_count;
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
    if (g_live.ai.io_stopping) {
        live_lock_release();
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (worker_starting(g_live.ai.worker) || g_live.ai.io_count + g_live.ai.io_reserving >= LIVE_AI_IO_CAP) {
        live_lock_release();
        return XIAOTAI_ERR_BUSY;
    }
    /* Reserve capacity and keep reset from crossing this unlocked allocation. */
    ++g_live.ai.io_reserving;
    live_lock_release();
    live_ai_io_op_t *queued = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof *queued);
    if (queued) *queued = *op;

    live_lock_acquire();
    if (g_live.ai.io_stopping || worker_starting(g_live.ai.worker) || !queued) {
        const xiaotai_err_t err = g_live.ai.io_stopping ? XIAOTAI_ERR_INVALID_STATE :
                                  worker_starting(g_live.ai.worker) ? XIAOTAI_ERR_BUSY : XIAOTAI_ERR_NO_MEM;
        live_lock_release();
        free_ai_io(queued);
        live_lock_acquire();
        --g_live.ai.io_reserving;
        live_lock_release();
        return err;
    }
    --g_live.ai.io_reserving;
    const size_t tail = (g_live.ai.io_head + g_live.ai.io_count) % LIVE_AI_IO_CAP;
    if (queued->kind == LIVE_AI_IO_INTERRUPT || queued->kind == LIVE_AI_IO_SEND_CMD)
        queued->online_gen = g_live.online_gen;
    g_live.ai.io_queue[tail] = queued;
    ++g_live.ai.io_count;
    if (worker_live(g_live.ai.worker)) {
        live_lock_release();
        return XIAOTAI_OK;
    }
    /* No other producer may rely on this worker until creation succeeds. */
    g_live.ai.worker = AI_CREATING;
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
        g_live.ai.worker = worker_exit(g_live.ai.worker);
        /* The only entry is ours, unless reset already detached it. */
        queued = g_live.ai.io_queue[tail];
        g_live.ai.io_queue[tail] = NULL;
        g_live.ai.io_count = 0U;
        live_lock_release();
        free_ai_io(queued);
    }
    live_lock_acquire();
    g_live.ai.worker = worker_created(g_live.ai.worker);
    live_lock_release();
    if (err != XIAOTAI_OK) live_sess_notify_progress();
    return err;
}

void live_sess_format_session_id(uint64_t gen, char out[33])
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
