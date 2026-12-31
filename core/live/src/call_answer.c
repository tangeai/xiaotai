// SPDX-License-Identifier: MIT
/* Answer deadline, resource handover and access requests. */
#include "live_policy.h"
#include "call_internal.h"

#include <string.h>
#include "xiaotai/port/mem.h"

void live_sess_on_answer_timeout(void *ctx)
{
#if CORE_ANY_CALL
    const uint64_t gen = (uint64_t)(uintptr_t)ctx;
    bool expired = false;
    live_lock_acquire();
    if (g_live.ai.io_stopping) {
        live_lock_release();
        return;
    }
    char room[64] = {0};
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    if (live_snap_locked()->call.generation == gen && live_sess_deadline_expired(g_live.call.answer_deadline_us) &&
        (live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING ||
         live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING ||
         live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING)) {
        if (!live_snap_locked()->call.incoming) memcpy(room, g_live.call_room, sizeof room);
        g_live.call.answer_timer_id = 0U;
        ++g_sess.view_depth;
        expired = true;
    }
    live_lock_release();
    if (!expired) {
        live_diag_count_stale();
        return;
    }
    live_sess_add_call_notice(LIVE_NOTICE_END, cs, cops.call_cancel, room);
    live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
    live_sess_start_call_notices();
    live_lock_acquire();
    live_sess_leave_view_locked();
    live_lock_release();
#else
    (void)ctx;
#endif
}

#if CORE_ANY_CALL
xiaotai_err_t live_call_restart_answer_locked(uint64_t gen, uint32_t ms)
{
    if (g_live.call.answer_timer_id) xiaotai_timer_cancel(g_live.call.answer_timer_id);
    g_live.call.answer_timer_id = 0;
    g_live.call.answer_deadline_us = xiaotai_time_us() + (int64_t)ms * 1000;
    return xiaotai_timer_start(ms, live_sess_on_answer_timeout, (void *)(uintptr_t)gen, &g_live.call.answer_timer_id);
}

/* The platform is still busy with another request, such as a contact refresh or
 * the call request an early answer overtook. Go back to ANSWERING and ask again
 * from the drain retry timer. answer_deadline_us still ends the call. */
static bool retry_call_access_owner(uint64_t gen, uint64_t rtc_gen)
{
    live_lock_acquire();
    const bool retry = live_snap_locked()->call.generation == gen && g_live.call.rtc_gen == rtc_gen &&
                       live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING &&
                       live_sess_busy_wait_locked(&g_live.call.access_wait, gen) &&
                       live_view_call_step_locked(CALL_RETRY_ACCESS);
    if (retry) {
        g_live.call.rtc_gen = 0U;
        g_live.call.access_retry_gen = gen;
        live_publish_locked();
    }
    live_lock_release();
    if (retry) live_sess_arm_drain_retry_owner();
    return retry;
}

static void start_call_rtc_owner(uint64_t gen, uint64_t rtc, xiaotai_err_t err,
                                 xiaotai_cloud_service_access_ref ref)
{
    live_lock_acquire();
    if (g_live.ai.io_stopping || live_snap_locked()->call.generation != gen ||
        live_snap_locked()->call.state != XIAOTAI_UI_CALL_CONNECTING || g_live.call.rtc_gen != rtc) {
        live_lock_release();
        return;
    }
    const bool expired = g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us);
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t cops = g_live.cloud_ops;
    if (!expired && !err) {
        g_live.call.access_retry_gen = 0U;
        g_live.call.access_ref = ref;
        g_live.call.access = CALL_ACCESS_READY;
    }
    live_lock_release();
    if (expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (!err) err = cops.rtc_start ? cops.rtc_start(cs, XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc)
                                   : XIAOTAI_ERR_NOT_SUPPORTED;
    if (err == XIAOTAI_ERR_BUSY && retry_call_access_owner(gen, rtc)) return;
    if (err) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
        return;
    }
    live_lock_acquire();
    live_sess_clear_older_draining_locked(rtc);
    live_lock_release();
}

static void call_info_done(void *ctx)
{
    (void)ctx;
    if (!live_sess_enter_operation()) return;
    live_lock_acquire();
    const uint64_t rtc = g_live.call.info_ready_rtc;
    const uint64_t gen = g_live.call.info_biz_gen;
    const bool online = g_live.cloud_online && g_live.call.info_online_gen == g_live.online_gen &&
                        g_live.has_cloud_ops && g_live.cloud_session;
    const xiaotai_err_t err = online ? g_live.call.info_err : XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_cloud_service_access_ref ref = g_live.call.info_ref;
    g_live.call.info_ready_rtc = 0U;
    live_lock_release();
    if (rtc) start_call_rtc_owner(gen, rtc, err, ref);
    live_sess_leave_operation();
}

static bool info_current_locked(const live_ai_io_op_t *op)
{
    return !g_live.ai.io_stopping && live_snap_locked()->call.generation == op->biz_gen &&
           live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING && g_live.call.rtc_gen == op->rtc_gen;
}

void live_call_info_worker(const live_ai_io_op_t *op)
{
    live_lock_acquire();
    const bool current = info_current_locked(op) && !live_sess_deadline_expired(g_live.call.answer_deadline_us);
    const bool online = g_live.cloud_online && g_live.online_gen == op->online_gen && g_live.cloud_session == op->cs;
    live_lock_release();
    if (!current) return;
    xiaotai_cloud_service_access acc = {0};
    const xiaotai_err_t err = online ? op->cops.call_info(op->cs, op->handoff.peer_id, op->handoff.call_room, &acc)
                                     : XIAOTAI_ERR_INVALID_STATE;
    live_lock_acquire();
    if (!info_current_locked(op)) {
        live_lock_release();
        return;
    }
    g_live.call.info_ready_rtc = op->rtc_gen;
    g_live.call.info_biz_gen = op->biz_gen;
    g_live.call.info_online_gen = op->online_gen;
    g_live.call.info_err = g_live.cloud_session == op->cs ? err : XIAOTAI_ERR_INVALID_STATE;
    g_live.call.info_ref = acc.ref;
    const int64_t deadline = g_live.call.answer_deadline_us;
    live_lock_release();
    (void)live_sess_post_until(call_info_done, NULL, deadline, info_current_locked, op);
}

void live_call_connect_owner(uint64_t gen)
{
    char peer_id[65];
    char room_id[64];
    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {0};
    bool has_cloud = false;
    uint64_t rtc_gen = 0U;

    live_lock_acquire();
    if (live_snap_locked()->call.generation != gen || live_snap_locked()->call.state != XIAOTAI_UI_CALL_ANSWERING) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }
    if (live_sess_system_busy_locked()) {
        live_lock_release();
        live_sess_finish_call_owner(gen, XIAOTAI_UI_LOCAL_HANGUP, true);
        return;
    }
    if ((live_snap_locked()->call.incoming != 0U || live_snap_locked()->call_is_wechat) &&
        (g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us))) {
        live_lock_release();
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (g_live.draining_rtc_gen != 0U || live_sess_call_end_pending_locked()) {
        /* Previous RTC is still draining or the platform is still hearing about an earlier call. */
        if (!g_live.ai.io_stopping) g_live.call.access_retry_gen = gen;
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        return;
    }
    rtc_gen = live_alloc_rtc_gen_locked(gen);
    g_live.call.rtc_gen = rtc_gen;
    live_view_set_call_previous_released_locked(1U);
    live_view_call_step_locked(CALL_CONNECT);
    memcpy(peer_id, g_live.call.peer_id, sizeof peer_id);
    memcpy(room_id, g_live.call_room, sizeof room_id);
    const bool wechat = XIAOTAI_FEATURE_WECHAT && live_snap_locked()->call_is_wechat;
#if XIAOTAI_FEATURE_WECHAT
    const xiaotai_cloud_service_voip_ref ref = g_live.call.voip_ref;
#endif
    const uint64_t online = g_live.online_gen;
    /* Already there when only rtc_start was busy last time. */
    const bool has_access = g_live.call.access != CALL_ACCESS_NONE;
    const xiaotai_cloud_service_access_ref access = g_live.call.access_ref;
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    live_publish_locked();
    live_lock_release();

    if (!has_cloud) return;
    if (!has_access && !wechat && cops.call_info) {
        live_ai_io_op_t op = {.kind = LIVE_CALL_INFO, .biz_gen = gen, .rtc_gen = rtc_gen,
                              .online_gen = online, .cs = cs, .cops = cops};
        memcpy(op.handoff.peer_id, peer_id, sizeof peer_id);
        memcpy(op.handoff.call_room, room_id, sizeof room_id);
        if (live_sess_enqueue_ai_io(&op)) live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
        return;
    }
    xiaotai_cloud_service_access acc = {.ref = access};
    xiaotai_err_t err = XIAOTAI_OK;
#if XIAOTAI_FEATURE_WECHAT
    if (!has_access && wechat) err = cops.voip_access ? cops.voip_access(cs, ref, &acc) : XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    start_call_rtc_owner(gen, rtc_gen, err, acc.ref);
}
#endif

void live_sess_retry_voip_access_owner(void)
{
#if CORE_ANY_CALL
    uint64_t gen = 0U;
    bool run = false;
    live_lock_acquire();
    if (!g_live.ai.io_stopping && g_live.call.access_retry_gen != 0U &&
        live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING &&
        live_snap_locked()->call.generation == g_live.call.access_retry_gen) {
        gen = g_live.call.access_retry_gen;
        g_live.call.access_retry_gen = 0U;
        if (g_live.call.access_wait.gen == gen && !live_sess_busy_wait_locked(&g_live.call.access_wait, gen)) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        run = true;
    } else if (g_live.call.access_retry_gen != 0U) {
        g_live.call.access_retry_gen = 0U;
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
    }
    live_lock_release();
    if (!run || gen == 0U) return;
    const xiaotai_err_t drain_err = live_sess_recheck_draining_rtc_owner();
    if (drain_err == XIAOTAI_ERR_BUSY) {
        live_lock_acquire();
        if (!g_live.ai.io_stopping && live_snap_locked()->call.generation == gen &&
            live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING) {
            g_live.call.access_retry_gen = gen;
        }
        live_lock_release();
        live_sess_arm_drain_retry_owner();
        return;
    }
    if (drain_err != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, true);
        return;
    }
    live_call_connect_owner(gen);
#endif
}

void live_sess_handover_complete_job(void *ctx)
{
    live_sess_handover_msg_t *msg = (live_sess_handover_msg_t *)ctx;
    const uint64_t gen = msg->generation;
    const xiaotai_err_t res = msg->result;
    xiaotai_mem_free(msg);
    live_session_on_handover_complete(gen, res);
}

#if CORE_ANY_CALL
static void teardown_orphaned_ending_ai_owner(void)
{
    bool teardown_ending_ai = false;
    live_lock_acquire();
    if (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING) {
        live_sess_clear_ai_handoff_locked();
        teardown_ending_ai = true;
    }
    live_lock_release();
    if (teardown_ending_ai) (void)live_sess_teardown_fg_activity_owner();
}
#endif

void live_sess_on_answer_lease_failed_owner(uint64_t gen, bool timed_out)
{
#if CORE_ANY_CALL
    bool still_answering = false;
    bool expired = timed_out;
    live_lock_acquire();
    still_answering = !g_live.ai.io_stopping &&
                      g_live.call.handover_gen != 0U &&
                      g_live.call.handover_gen == gen &&
                      live_snap_locked()->call.generation == gen &&
                      live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (still_answering && !expired) {
        expired = g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us);
    }
    live_lock_release();
    if (!still_answering) return;
    live_sess_finish_call_owner(gen, expired ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_HANDOVER_FAILED, false);
    teardown_orphaned_ending_ai_owner();
#else
    (void)gen;
    (void)timed_out;
#endif
}

void live_sess_on_answer_lease_granted_owner(uint64_t gen)
{
#if CORE_ANY_CALL
    bool still_answering = false;
    bool ans_expired = false;
    bool defer = false;
    uint64_t drain_gen = 0U;
    xiaotai_err_t drain_err = XIAOTAI_OK;

    live_lock_acquire();
    still_answering = !g_live.ai.io_stopping &&
                      !live_sess_system_busy_locked() &&
                      g_live.call.handover_gen != 0U &&
                      g_live.call.handover_gen == gen &&
                      live_snap_locked()->call.generation == gen &&
                      live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING;
    if (still_answering) {
        ans_expired = g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us);
        defer = g_live.call.handover_defer;
        drain_gen = g_live.draining_rtc_gen;
        drain_err = g_live.call.handover_drain_err;
        g_live.call.handover_drain_err = XIAOTAI_OK;
    }
    live_lock_release();

    if (!still_answering) {
        live_sess_lease_release_owner(&g_live.call.lease);
        return;
    }
    if (ans_expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (drain_err != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }
    if (drain_gen != 0U) {
        const xiaotai_err_t recheck = live_sess_recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            return;
        }
        if (recheck != XIAOTAI_OK) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        live_lock_acquire();
        still_answering = g_live.call.handover_gen != 0U &&
                          g_live.call.handover_gen == gen &&
                          live_snap_locked()->call.generation == gen &&
                          live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING;
        ans_expired = still_answering &&
                      (g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us));
        drain_gen = g_live.draining_rtc_gen;
        live_lock_release();
        if (!still_answering) return;
        if (ans_expired) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (drain_gen != 0U) return;
    }

    if (!defer) {
        live_sess_handover_msg_t *msg =
            (live_sess_handover_msg_t *)xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*msg));
        if (!msg) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        msg->generation = gen;
        msg->result = XIAOTAI_OK;
        if (xiaotai_run(live_sess_handover_complete_job, msg) != XIAOTAI_OK) {
            xiaotai_mem_free(msg);
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        }
    }
#else
    (void)gen;
#endif
}

#if CORE_ANY_CALL
static bool answer_busy_lease_returning_owner(live_lease_t *slot)
{
    bool returning = false;
    bool check_snap = false;
    xiaotai_lease_key_t key = {0};

    live_lock_acquire();
    const bool can_wait = !g_live.ai.io_stopping &&
                          !xiaotai_quiesced() && !xiaotai_restart_pending();
    if (can_wait && slot->active) {
        if (slot->returning || slot->reclaimed) {
            returning = true;
            g_live.call.lease_retry = true;
        } else {
            check_snap = true;
            key = slot->key;
        }
    }
    live_lock_release();

    if (!check_snap) return returning;

    xiaotai_lease_snapshot_t snap = {0};
    if (xiaotai_lease_snapshot(key, &snap) == XIAOTAI_OK &&
        (snap.returning != 0U || snap.recovering != 0U)) {
        live_lock_acquire();
        if (!g_live.ai.io_stopping && !xiaotai_quiesced() && !xiaotai_restart_pending() &&
            slot->active &&
            slot->key.id == key.id &&
            slot->key.generation == key.generation) {
            if (snap.returning != 0U) slot->returning = true;
            if (snap.recovering != 0U) {
                slot->reclaimed = true;
                slot->returning = true;
            }
            g_live.call.lease_retry = true;
            returning = true;
        }
        live_lock_release();
    }
    return returning;
}

static bool awaiting_answer_lease_locked(uint64_t gen)
{
    return gen && !g_live.ai.io_stopping && !live_sess_system_busy_locked() &&
           g_live.call.handover_gen == gen && live_snap_locked()->call.generation == gen &&
           live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING && !g_live.call.lease.active;
}
#endif

void live_call_request_answer_lease_owner(uint64_t gen)
{
#if CORE_ANY_CALL
    bool still_answering = false;
    bool ans_expired = false;
    uint8_t down = 0U;
    xiaotai_video_mode_t mode = XIAOTAI_VIDEO_OFF;
    uint64_t prev_draining = 0U;
    int64_t ans_deadline = 0;

    live_lock_acquire();
    still_answering = awaiting_answer_lease_locked(gen);
    if (still_answering) {
        ans_deadline = g_live.call.answer_deadline_us;
        ans_expired = ans_deadline <= 0 || live_sess_deadline_expired(ans_deadline);
        prev_draining = g_live.draining_rtc_gen;
        g_live.call.lease_retry = false;
    }
    /* The last call keeps its lease until its RTC is out. */
    const bool lease_draining = !g_live.ai.io_stopping && g_live.call.handover_gen != 0U && g_live.call.handover_gen == gen &&
                                g_live.call.lease.active && g_live.call.lease_draining_rtc_gen != 0U;
    if (lease_draining) g_live.call.lease_retry = true;
    live_lock_release();

    if (lease_draining) live_sess_arm_drain_retry_owner();
    if (!still_answering) return;
    if (ans_expired) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        teardown_orphaned_ending_ai_owner();
        return;
    }

    if (prev_draining != 0U) {
        const xiaotai_err_t recheck = live_sess_recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            if (!g_live.ai.io_stopping && g_live.call.handover_gen != 0U &&
                g_live.call.handover_gen == gen && live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING) {
                g_live.call.lease_retry = true;
            }
            live_lock_release();
            live_sess_arm_drain_retry_owner();
            return;
        }
        if (recheck != XIAOTAI_OK) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
            teardown_orphaned_ending_ai_owner();
            return;
        }
    }

    /* RTC_IDLE may have synchronously returned the listener's LINK.
     * Revalidate both the attempt and the remaining holders after drain. */
    live_lock_acquire();
    if (!awaiting_answer_lease_locked(gen)) {
        live_lock_release();
        return;
    }
    down = g_live.call.down;
    mode = g_live.call.video_mode;
    const bool preempt = g_live.call.auto_generation != gen ||
        g_xiaotai_product_policy.call_policy.busy_policy == XIAOTAI_BUSY_PREEMPT_BY_PRIORITY ||
        (!xiaotai_lease_idle() && live_sess_background_only_locked());
    live_lock_release();

    const int64_t now = xiaotai_time_us();
    const int64_t cap_dl = now + LIVE_LEASE_HANDOFF_TIMEOUT_US;
    const int64_t req_dl = ans_deadline < cap_dl ? ans_deadline : cap_dl;
    const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                          (mode != XIAOTAI_VIDEO_OFF ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                          (down ? XIAOTAI_RESOURCE_SCREEN : 0U);
    const xiaotai_lease_request_t call_req = {
        .name = "call",
        .generation = gen,
        .resources = mask,
        .may_preempt = preempt,
        .deadline_us = req_dl,
    };
    xiaotai_lease_key_t key = {0};
    const xiaotai_err_t lerr = xiaotai_lease_request(&call_req, &key);
    if (lerr == XIAOTAI_ERR_TIMEOUT) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }
    if (lerr == XIAOTAI_ERR_BUSY) {
        const bool fg_returning = answer_busy_lease_returning_owner(&g_live.fg_lease);
        const bool media_returning = answer_busy_lease_returning_owner(&g_live.view.media_lease);
        if (fg_returning || media_returning) {
            live_sess_arm_drain_retry_owner();
            return;
        }
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }
    if (lerr != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }

    xiaotai_lease_snapshot_t lsnap = {0};
    if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK) {
        live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, false);
        teardown_orphaned_ending_ai_owner();
        return;
    }
    const bool granted = (lsnap.held == mask && lsnap.pending == 0U);
    live_lock_acquire();
    g_live.call.lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = granted};
    g_live.call.lease_draining_rtc_gen = 0U;
    live_lock_release();

    if (granted) {
        live_sess_on_answer_lease_granted_owner(gen);
    }
#else
    (void)gen;
#endif
}

void live_sess_retry_answer_lease_owner(void)
{
#if CORE_ANY_CALL
    uint64_t gen = 0U;
    live_lock_acquire();
    if (!g_live.ai.io_stopping && g_live.call.lease_retry &&
        g_live.call.handover_gen != 0U && live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING &&
        g_live.call.handover_gen == live_snap_locked()->call.generation) {
        gen = live_snap_locked()->call.generation;
    } else {
        g_live.call.lease_retry = false;
    }
    live_lock_release();
    if (gen != 0U) {
        live_call_request_answer_lease_owner(gen);
    }
#endif
}

#if CORE_ANY_CALL
static void live_session_on_handover_complete_impl(uint64_t generation, xiaotai_err_t result)
{
    bool valid = false;
    bool expired = false;
    bool needs_recheck = false;

    live_lock_acquire();
    valid = g_live.call.handover_gen != 0U &&
            g_live.call.handover_gen == generation &&
            live_snap_locked()->call.generation == generation &&
            live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING &&
            (result != XIAOTAI_OK || (g_live.call.lease.active && g_live.call.lease.granted));
    if (valid) {
        if (live_snap_locked()->call.incoming != 0U &&
            (g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us))) {
            expired = true;
            g_live.call.handover_gen = 0U;
        } else if (result == XIAOTAI_OK && g_live.draining_rtc_gen != 0U) {
            needs_recheck = true;
        } else {
            g_live.call.handover_gen = 0U;
        }
    }
    live_lock_release();

    if (!valid) {
        live_diag_count_stale();
        return;
    }
    if (expired) {
        live_sess_finish_call_owner(generation, XIAOTAI_UI_ANSWER_TIMEOUT, true);
        return;
    }
    if (needs_recheck) {
        const xiaotai_err_t recheck = live_sess_recheck_draining_rtc_owner();
        if (recheck == XIAOTAI_ERR_BUSY) {
            /* Previous RTC is still draining; keep waiting for its CLOSED event. */
            return;
        }
        if (recheck != XIAOTAI_OK) {
            live_sess_finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, false);
            return;
        }
        bool still_valid = false;
        bool late_expired = false;
        bool still_draining = false;
        live_lock_acquire();
        still_valid = g_live.call.handover_gen != 0U &&
                      g_live.call.handover_gen == generation &&
                      live_snap_locked()->call.generation == generation &&
                      live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING;
        if (still_valid) {
            if (live_snap_locked()->call.incoming != 0U &&
                (g_live.call.answer_deadline_us <= 0 || live_sess_deadline_expired(g_live.call.answer_deadline_us))) {
                late_expired = true;
                g_live.call.handover_gen = 0U;
            } else if (g_live.draining_rtc_gen != 0U) {
                still_draining = true;
            } else {
                g_live.call.handover_gen = 0U;
            }
        }
        live_lock_release();
        if (!still_valid) return;
        if (late_expired) {
            live_sess_finish_call_owner(generation, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (still_draining) return;
    }
    if (result != XIAOTAI_OK) {
        live_sess_finish_call_owner(generation, XIAOTAI_UI_HANDOVER_FAILED, false);
        return;
    }
    live_diag_count_handover_done();
    live_call_connect_owner(generation);
}
#endif

void live_session_on_handover_complete(uint64_t generation, xiaotai_err_t result)
{
#if CORE_ANY_CALL
    if (!live_sess_enter_operation()) return;
    live_session_on_handover_complete_impl(generation, result);
    live_sess_leave_operation();
#else
    (void)generation;
    (void)result;
#endif
}
