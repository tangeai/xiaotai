// SPDX-License-Identifier: MIT
/* VoIP and device call signalling. */
#include "live_policy.h"
#include "call_internal.h"

#include <string.h>

/* ------------------------------------------- VoIP & device dial / signals */

bool live_call_signal_enabled(const xiaotai_cloud_service_call_signal *signal)
{
    if (signal->kind != XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) return true;
    if (!signal->video) return XIAOTAI_FEATURE_CALL;
    /* The cloud delivers on the owner. An audio-only build still owes the
     * peer a decline, but must not queue unsupported video from other tasks. */
    return XIAOTAI_FEATURE_VIDEO_CALL || (XIAOTAI_FEATURE_CALL && (live_audio_fallback() || xiaotai_on_owner()));
}

#if CORE_ANY_CALL
static bool can_fallback_to_audio(bool wechat)
{
    return live_audio_fallback() && (wechat || XIAOTAI_FEATURE_CALL);
}

static bool accept_audio_locked(void)
{
    if (!can_fallback_to_audio(live_snap_locked()->call_is_wechat)) return false;
    live_agree_video_locked((live_call_video_t){0});
    live_view_set_call_video_locked(0);
    return true;
}

static bool match_answer_locked(bool video, uint8_t dir, xiaotai_cloud_service_peer_video peer)
{
    if (!live_snap_locked()->call.video) return true;
    if (!video) return accept_audio_locked();
    const bool wechat = live_snap_locked()->call_is_wechat;
    live_call_video_t pair = live_match_video_locked(peer, dir, wechat);
    /* A device answer can correct a cached codec, but cannot add a direction
     * for which the dial did not acquire the camera or screen. */
    const uint32_t held = g_live.call.lease.granted ? g_live.call.lease.mask : 0;
    if (!(held & XIAOTAI_RESOURCE_CAMERA) || !g_live.call.video_mode ||
        (wechat && pair.up != g_live.call.video_mode)) pair.up = 0;
    if (!(held & XIAOTAI_RESOURCE_SCREEN) || !g_live.call.down ||
        (wechat && pair.down != g_live.call.down)) pair.down = 0;
    if (!live_video_direction(pair)) return accept_audio_locked();
    live_agree_video_locked(pair);
    return true;
}

#endif

#if XIAOTAI_FEATURE_WECHAT
/* Consumes live_lock on every exit. */
static void voip_incoming_locked(const xiaotai_cloud_service_voip_signal *sig)
{
    if (live_waiting_voip_locked(sig)) {
        live_lock_release();
        return;
    }
    /* A delayed duplicate can arrive after another invitation has rung.
     * Cover both cloud slots and one notification still draining locally. */
    xiaotai_cloud_service_voip_ref *recent = g_live.call.last_incoming;
    for (size_t i = 0; i < sizeof g_live.call.last_incoming / sizeof *recent; ++i) {
        if (!memcmp(&sig->ref, &recent[i], sizeof sig->ref)) {
            live_lock_release();
            return;
        }
    }
    if (sig->attempt || !memcmp(&sig->ref, &g_live.call.voip_ref, sizeof sig->ref)) {
        live_lock_release();
        return;
    }
    memmove(recent + 1, recent, sizeof g_live.call.last_incoming - sizeof *recent);
    recent[0] = sig->ref;
    live_sess_voip_rejection_t invitation = {g_live.cloud_session, g_live.cloud_ops.voip_reject, sig->ref,
                                             XIAOTAI_CLOUD_SERVICE_VOIP_DECLINED};
    if (live_sess_system_busy_locked()) {
        live_lock_release();
        invitation.reason = XIAOTAI_CLOUD_SERVICE_VOIP_BUSY;
        live_call_reject_voip_owner(invitation);
        return;
    }
    const live_call_video_t pair = live_incoming_voip_video_locked(sig);
    const bool video = live_video_direction(pair) != XIAOTAI_UI_CALL_VIDEO_NONE;
    if (sig->video && !video && !can_fallback_to_audio(true)) {
        live_lock_release();
        live_call_reject_voip_owner(invitation);
        return;
    }
    const bool busy = live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE;
    if (busy && live_call_wait_for_answer_locked(NULL, &invitation, sig->name, video, pair)) {
        live_lock_release();
        return;
    }
    const uint64_t incoming = live_alloc_gen_locked();
    uint32_t timer;
    if (busy || xiaotai_timer_start(g_live.config.ring_timeout_ms, live_call_on_ring_timeout,
                                    (void *)(uintptr_t)incoming, &timer)) {
        if (busy) {
            live_view_count_busy_rejects_locked();
            live_view_set_call_second_reason_locked(XIAOTAI_UI_BUSY_REJECT);
            live_publish_locked();
        }
        live_lock_release();
        invitation.reason = XIAOTAI_CLOUD_SERVICE_VOIP_BUSY;
        live_call_reject_voip_owner(invitation);
        return;
    }
    g_live.call.ring_timer_id = timer;
    g_live.call.ring_deadline_us = xiaotai_time_us() + (int64_t)g_live.config.ring_timeout_ms * 1000;
    g_sess.outgoing = (live_sess_voip_attempt_t){0};
    g_live.call.online = sig->online_gen;
    g_live.call_room[0] = g_live.call.peer_id[0] = 0;
    g_sess.incoming = invitation;
    g_live.call.voip_ref = sig->ref;
    g_live.call.contact_index_valid = false;
    g_live.call.contact_index = 0U;
    live_view_ring_locked(incoming, video, true);
    live_agree_video_locked(pair);
    live_view_set_peer_locked(sig->name);
    live_publish_locked();
    live_lock_release();
    live_ring_start_owner();
    live_auto_answer_owner(incoming);
}

static void voip_owner(const xiaotai_cloud_service_voip_signal *sig)
{
    live_lock_acquire();
    if (g_live.ai.io_stopping || !sig->online_gen || sig->online_gen != g_live.online_gen ||
        sig->ref.opaque[0] != sig->online_gen || !sig->ref.opaque[1]) {
        live_lock_release();
        return;
    }
    /* A peer terminal event also frees its cloud slot. Do not carry that
     * retry into the next invitation while BUSINESS remains occupied. */
    for (unsigned i = 0; i < LIVE_REJECT_CAP; ++i) {
        live_sess_voip_rejection_t *pending = &g_sess.reject_pending[i];
        if (!pending->session) continue;
        if (pending->ref.opaque[0] != sig->online_gen ||
            (sig->kind >= XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED &&
             !memcmp(&pending->ref, &sig->ref, sizeof sig->ref)))
            *pending = (live_sess_voip_rejection_t){0};
    }
    const uint64_t gen = live_snap_locked()->call.generation;
    const uint8_t state = live_snap_locked()->call.state;
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_INCOMING) {
        voip_incoming_locked(sig);
        return;
    }
    if (sig->kind >= XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED && live_waiting_voip_locked(sig)) {
        live_lock_release();
        return;
    }
    const bool inflight_wx = g_live.ai.target == AI_INFLIGHT && !live_snap_locked()->call.incoming &&
                             state == XIAOTAI_UI_CALL_DIALING && sig->attempt != 0U && sig->attempt == gen;
    if (!live_snap_locked()->call_is_wechat || g_live.call.online != sig->online_gen ||
        (!inflight_wx && sig->attempt != g_sess.outgoing.attempt) ||
        (g_live.call.voip_ref.opaque[1] && memcmp(&sig->ref, &g_live.call.voip_ref, sizeof sig->ref))) {
        live_lock_release();
        return;
    }
    if (inflight_wx && g_sess.outgoing.attempt == 0U && g_live.has_cloud_ops && g_live.cloud_session &&
        g_live.cloud_ops.voip_cancel) {
        g_sess.outgoing = (live_sess_voip_attempt_t){g_live.cloud_session, g_live.cloud_ops.voip_cancel, gen};
    }
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_ANSWERED && state == XIAOTAI_UI_CALL_DIALING) {
        if (live_sess_system_busy_locked()) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_LOCAL_HANGUP, true);
            return;
        }
        if (live_sess_deadline_expired(g_live.call.answer_deadline_us)) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_ANSWER_TIMEOUT, true);
            return;
        }
        if (live_call_restart_answer_locked(gen, WECHAT_STAGE_MS)) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_CLOUD_FAILED, true);
            return;
        }
        const xiaotai_cloud_service_peer_video peer =
            live_voip_peer_video(sig->peer_video, sig->bridge_up, sig->bridge_down);
        if (!match_answer_locked(sig->video, sig->video_dir, peer)) {
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_MEDIA_FAILED, true);
            return;
        }
        g_live.call.voip_ref = sig->ref;
        g_live.call.peer = CALL_PEER_ANSWERED;
        live_view_call_step_locked(CALL_ACCEPT);
        live_publish_locked();
        live_lock_release();
        live_ring_stop_owner();
        const xiaotai_err_t drain_err = live_sess_recheck_draining_rtc_owner();
        if (drain_err == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            if (!g_live.ai.io_stopping && live_snap_locked()->call.generation == gen &&
                live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING) {
                g_live.call.access_retry_gen = gen;
            }
            live_lock_release();
            live_sess_arm_drain_retry_owner();
        } else if (drain_err != XIAOTAI_OK) {
            live_sess_finish_call_owner(gen, XIAOTAI_UI_HANDOVER_FAILED, true);
        } else {
            live_call_connect_owner(gen);
        }
        return;
    }
    live_lock_release();
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_CANCELLED)
        live_sess_finish_call_owner(gen, XIAOTAI_UI_PEER_CANCEL, true);
    else if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_REJECTED)
        live_sess_finish_call_owner(gen, XIAOTAI_UI_PEER_REJECT, true);
    else if (sig->kind == XIAOTAI_CLOUD_SERVICE_VOIP_ENDED)
        live_sess_finish_call_owner(gen, XIAOTAI_UI_PEER_HANGUP, true);
}
#endif

void live_voip_signal(const xiaotai_cloud_service_voip_signal *sig)
{
#if XIAOTAI_FEATURE_WECHAT
    if (!sig) return;
    if (!live_sess_enter_operation()) return;
    voip_owner(sig);
    live_sess_leave_operation();
#else
    (void)sig;
#endif
}

#if CORE_DEVICE_CALL
static void record_dial_end_locked(const xiaotai_cloud_service_call_signal *sig, xiaotai_ui_call_reason_t reason)
{
    /* Keep the first reason per room. Duplicate deliveries must not evict another candidate. */
    for (unsigned i = 0; i < LIVE_DIAL_END_CAP; ++i) {
        if (g_live.call.dial_ends[i].generation == live_snap_locked()->call.generation &&
            !strcmp(g_live.call.dial_ends[i].room, sig->room_id)) return;
    }
    live_dial_end_t *end = &g_live.call.dial_ends[g_live.call.next_dial_end];
    end->generation = live_snap_locked()->call.generation;
    end->online_gen = sig->online_generation;
    end->reason = reason;
    live_copy_utf8(end->room, sizeof end->room, sig->room_id);
    g_live.call.next_dial_end = (g_live.call.next_dial_end + 1U) % LIVE_DIAL_END_CAP;
}

/* Consumes live_lock on every exit. */
static void device_incoming_locked(const xiaotai_cloud_service_call_signal *sig)
{
    /* A retransmission must not decline an existing ring if capabilities changed. */
    const bool busy = live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE;
    const bool same_device = !live_snap_locked()->call_is_wechat && sig->room_id[0] &&
                             !strcmp(g_live.call_room, sig->room_id) && !strcmp(g_live.call.peer_id, sig->caller_id);
    if (busy && (same_device || live_waiting_device_locked(sig))) {
        live_lock_release();
        live_diag_count_dup_ring();
        return;
    }
    const live_call_video_t pair = live_match_video_locked(sig->peer_video, sig->video ? sig->video_dir : 0, false);
    const bool video = live_video_direction(pair) != XIAOTAI_UI_CALL_VIDEO_NONE;
    if (live_sess_system_busy_locked() || (sig->video && !video && !can_fallback_to_audio(false))) {
        live_sess_add_call_notice(LIVE_NOTICE_REJECT, g_live.cloud_session, g_live.cloud_ops.call_reject, sig->room_id);
        live_lock_release();
        live_sess_start_call_notices();
        return;
    }
    if (busy) {
        if (live_call_wait_for_answer_locked(sig, NULL, NULL, video, pair)) {
            live_lock_release();
            return;
        }
        /* Second distinct incoming call: auto BUSY_REJECT, keep primary untouched! */
        live_view_count_busy_rejects_locked();
        live_view_set_call_second_reason_locked(XIAOTAI_UI_BUSY_REJECT);
        live_publish_locked();
        live_sess_add_call_notice(LIVE_NOTICE_REJECT, g_live.cloud_session, g_live.cloud_ops.call_reject, sig->room_id);
        live_lock_release();
        live_sess_start_call_notices();
        return;
    }

    /* Fresh incoming call while call state is IDLE. Arm the ring timeout
     * timer FIRST; never enter RINGING without an active deadline timer. */
    const uint64_t gen = live_alloc_gen_locked();
    const uint32_t ring_ms = g_live.config.ring_timeout_ms;
    live_lock_release();

    const int64_t ring_deadline = xiaotai_time_us() + (int64_t)ring_ms * 1000;
    uint32_t tid = 0U;
    if (xiaotai_timer_start(ring_ms, live_call_on_ring_timeout, (void *)(uintptr_t)gen, &tid) != XIAOTAI_OK) {
        live_lock_acquire();
        if (gen > g_live_variant.account_epoch)
            live_sess_add_call_notice(LIVE_NOTICE_REJECT, g_live.cloud_session, g_live.cloud_ops.call_reject, sig->room_id);
        live_lock_release();
        live_sess_start_call_notices();
        return;
    }

    live_lock_acquire();
    if (!g_live.registered || gen <= g_live_variant.account_epoch || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE) {
        live_lock_release();
        xiaotai_timer_cancel(tid);
        return;
    }
    g_live.call.ring_timer_id = tid;
    g_live.call.ring_deadline_us = ring_deadline;
    g_live.call.rtc_gen = 0U;
    g_live.call.contact_index_valid = false;
    g_live.call.contact_index = 0U;
    g_live.call.online = sig->online_generation;
    live_view_ring_locked(gen, video, false);
    live_agree_video_locked(pair);
    live_copy_utf8(g_live.call_room, sizeof g_live.call_room, sig->room_id);
    live_copy_utf8(g_live.call.peer_id, sizeof g_live.call.peer_id, sig->caller_id);
    live_view_set_peer_locked(live_call_resolve_peer_name_locked(sig->caller_id));
    live_publish_locked();
    live_lock_release();
    live_ring_start_owner();
    live_auto_answer_owner(gen);
}

static void live_session_on_call_signal_impl(const xiaotai_cloud_service_call_signal *sig)
{
    /* A peer answer can overtake the owner job that publishes the dial room.
     * Drain in dispatch order before taking live_lock: RTC startup may reenter. */
    live_sess_flush_pending_ai_fail_owner();
    live_sess_flush_pending_ai_handoff_owner();
    live_sess_flush_pending_ai_handoff_target_owner();
    live_sess_flush_pending_view_io_owner();

    live_lock_acquire();
    if (!g_live.registered || g_live.online_gen == 0U || sig->online_generation != g_live.online_gen) {
        live_lock_release();
        live_diag_count_stale();
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_CANCEL && live_waiting_device_locked(sig)) {
        live_lock_release();
        return;
    }
    if (live_snap_locked()->call_is_wechat && sig->kind != XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) {
        live_lock_release();
        return;
    }
    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_INCOMING) {
        device_incoming_locked(sig);
        return;
    }

    if (sig->kind == XIAOTAI_CLOUD_SERVICE_CALLEE_ANSWERED) {
        if (live_sess_system_busy_locked()) {
            live_lock_release();
            return;
        }
        bool match = live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING && g_live.call.peer == CALL_PEER_WAITING &&
                     sig->room_id[0] && !strcmp(g_live.call_room, sig->room_id);
        uint64_t gen = live_snap_locked()->call.generation;
        if (match && !match_answer_locked(sig->video, sig->video_dir, sig->peer_video)) {
            g_live.call.peer = CALL_PEER_ANSWERED;
            live_lock_release();
            live_sess_finish_call_owner(gen, XIAOTAI_UI_MEDIA_FAILED, true);
            return;
        }
        live_lock_release();
        if (match) live_call_device_answer_owner(gen, false);
        return;
    }

    const uint8_t state = live_snap_locked()->call.state;
    const bool same_call = state != XIAOTAI_UI_CALL_IDLE && g_live.call_room[0] && sig->room_id[0] &&
                           !strcmp(g_live.call_room, sig->room_id);
    const bool reject = sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_REJECT;
    const bool cancel = sig->kind == XIAOTAI_CLOUD_SERVICE_CALL_CANCEL;
    const bool room_cancel = sig->kind == XIAOTAI_CLOUD_SERVICE_ROOM_CANCEL;
    const xiaotai_ui_call_reason_t reason = reject ? XIAOTAI_UI_PEER_REJECT :
                                            cancel ? XIAOTAI_UI_PEER_CANCEL : XIAOTAI_UI_PEER_HANGUP;
    if ((reject || cancel || room_cancel) && state == XIAOTAI_UI_CALL_DIALING && !live_snap_locked()->call.incoming &&
        !g_live.call_room[0] && sig->room_id[0] && g_live.call.online == sig->online_generation &&
        g_live.ai.target != AI_EMPTY) {
        record_dial_end_locked(sig, reason);
        live_lock_release();
        return;
    }
    if (reject || cancel || (room_cancel && same_call)) {
        const uint64_t gen = live_snap_locked()->call.generation;
        live_lock_release();
        if (!same_call || (reject && state != XIAOTAI_UI_CALL_DIALING)) {
            live_diag_count_stale();
            return;
        }
        live_sess_finish_platform_call_owner(gen, reason, state != XIAOTAI_UI_CALL_RINGING);
        return;
    }

    if (room_cancel) {
        bool match = live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE &&
                     g_live.room.active.id[0] != '\0' &&
                     strcmp(g_live.room.active.id, sig->room_id) == 0;
        bool recorded = g_live.call.resume_online == sig->online_generation &&
                        sig->room_id[0] && !strcmp(sig->room_id, g_live.call.resume_room.id);
        if (recorded) live_clear_resume_locked();
        if (!match && sig->room_id[0] != '\0') {
            bool teardown_now = false;
            recorded = live_sess_record_room_closed_if_inflight_locked(sig->room_id, &teardown_now) || recorded;
            if (recorded && teardown_now) match = true;
        }
        live_lock_release();
        if (match) (void)live_sess_teardown_fg_activity_owner();
        else if (!recorded) live_diag_count_stale();
        return;
    }

    live_lock_release();
}

#endif

void live_session_on_call_signal(const xiaotai_cloud_service_call_signal *sig)
{
#if CORE_DEVICE_CALL
    if (!sig || !live_call_signal_enabled(sig) || !live_sess_enter_operation()) return;
    live_session_on_call_signal_impl(sig);
    live_sess_leave_operation();
#else
    (void)sig;
#endif
}
