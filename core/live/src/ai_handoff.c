// SPDX-License-Identifier: MIT
#include "live_session_internal.h"
#include "call_video.h"

#include <string.h>

/* ------------------------------------------- AI voice intent handoff */

/* Keep the identity across lease acquisition. Only devices may display a
 * missing name as the ID. The WeChat route is read again after acquisition. */
static void handoff_peer_locked(const live_ai_handoff_t *handoff, char id[65], char name[65])
{
    if (handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL) {
        const live_wechat_entry_t *contact = &g_live.wechats[handoff->device_index];
        memcpy(id, contact->id, sizeof contact->id);
        live_copy_utf8(name, sizeof contact->display_name,
                       handoff->wechat_name[0] ? handoff->wechat_name : handoff->wechat_contact.name);
    } else {
        const live_device_entry_t *contact = &g_live.devices[handoff->device_index];
        memcpy(id, contact->id, sizeof contact->id);
        memcpy(name, contact->name[0] ? contact->name : contact->id, sizeof contact->name);
    }
}

void live_sess_execute_ai_handoff_target_owner(const live_ai_handoff_t *handoff)
{
    if (!handoff || handoff->kind == LIVE_AI_HANDOFF_NONE) return;
    if (!live_sess_enter_operation()) return;

    if (handoff->kind == LIVE_AI_HANDOFF_DEVICE_CALL || handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL) {
        const bool wechat = handoff->kind == LIVE_AI_HANDOFF_WECHAT_CALL;
        const bool cancel_busy = wechat && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY;
        if (cancel_busy) live_sess_arm_drain_retry_owner();

        char peer_id[65] = {0};
        char peer_name[65] = {0};
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        uint64_t online = 0U;
        uint64_t gen = 0U;
        uint32_t timeout = 0U;
        live_call_video_t pair = {0};
        bool ready = false;

        live_lock_acquire();
        if (!g_live.ai.io_stopping && !live_sess_system_busy_locked() && g_live.cloud_online &&
            g_live.ai.target == AI_EMPTY &&
            g_live.online_gen == handoff->online_gen &&
            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
            !live_sess_foreground_open_locked() && !g_live.call.lease.active &&
            live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
            live_snap_locked()->contacts_generation != 0U && live_snap_locked()->contacts_generation == handoff->book_gen &&
            (!wechat ? (handoff->device_index < live_snap_locked()->device_count && g_live.cloud_ops.call_request != NULL)
                     : (handoff->device_index < g_live.wechat_entry_count && g_live.cloud_ops.voip_cancel != NULL &&
                        (handoff->has_opaque_ref ? g_live.cloud_ops.voip_call_by_ref != NULL
                                                 : g_live.cloud_ops.voip_call != NULL)))) {
            online = g_live.online_gen;
            if (handoff->video)
                pair = live_dial_video_locked(wechat ? XIAOTAI_UI_WECHAT_VIDEO_DIAL : XIAOTAI_UI_VIDEO_DIAL,
                                              handoff->device_index);
            handoff_peer_locked(handoff, peer_id, peer_name);
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
            gen = live_alloc_gen_locked();
            live_sess_remember_dial_locked(gen, peer_name, handoff->video);
            timeout = g_live.config.ring_timeout_ms;
            ready = true;
        }
        live_lock_release();

        if (!ready) {
            live_sess_leave_operation();
            return;
        }
        if (cancel_busy || (handoff->video && !live_video_direction(pair))) {
            live_sess_publish_dial_failure(gen);
            live_sess_leave_operation();
            return;
        }

        const bool video = handoff->video;
        const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK |
                              (pair.up ? XIAOTAI_RESOURCE_CAMERA : 0U) |
                              (pair.down ? XIAOTAI_RESOURCE_SCREEN : 0U);
        const xiaotai_lease_request_t call_req = {
            .name = "call",
            .generation = gen,
            .resources = mask,
            .may_preempt = true,
            .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
        };
        xiaotai_lease_key_t key = {0};
        if (xiaotai_lease_request(&call_req, &key) != XIAOTAI_OK) {
            live_sess_publish_dial_failure(gen);
            live_sess_leave_operation();
            return;
        }
        xiaotai_lease_snapshot_t lsnap = {0};
        if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK || lsnap.held != mask || lsnap.pending != 0U) {
            if (lsnap.pending != 0U) (void)xiaotai_lease_cancel(key);
            else if (lsnap.held != 0U) (void)xiaotai_lease_confirm_return(key, lsnap.held);
            live_sess_publish_dial_failure(gen);
            live_sess_leave_operation();
            return;
        }

        live_lock_acquire();
        if (g_live.ai.io_stopping || live_sess_system_busy_locked() || !g_live.cloud_online ||
            g_live.online_gen != online ||
            live_sess_foreground_open_locked() || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE) {
            live_lock_release();
            (void)xiaotai_lease_confirm_return(key, mask);
            live_sess_leave_operation();
            return;
        }
        /* Publish state and deadline before arming the timer so an early timeout cannot be lost. */
        g_sess.outgoing = (live_sess_voip_attempt_t){0};
        g_live.call.voip_ref = (xiaotai_cloud_service_voip_ref){0};
        g_live.call.online = online;
        g_live.call.lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = true};
        g_live.call.lease_draining_rtc_gen = 0U;
        g_live.call.rtc_gen = 0U;
        g_live.call.answer_timer_id = 0U;
        g_live.call.answer_deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
        live_view_set_no_memory_locked(0U);
        live_view_dial_locked(gen, video, wechat);
        live_agree_video_locked(pair);
        const bool index_valid = handoff->book_gen == live_snap_locked()->contacts_generation;
        /* A no-op refresh can rotate a route while the AI returns its lease. */
        const xiaotai_cloud_service_wechat_ref route = index_valid && wechat && handoff->has_opaque_ref
            ? g_live.wechats[handoff->device_index].opaque_ref : handoff->opaque_ref;
        g_live.call.contact_index_valid = index_valid;
        g_live.call.contact_index = index_valid ? handoff->device_index : 0U;
        live_view_set_peer_locked(peer_name);
        memcpy(g_live.call.peer_id, peer_id, sizeof g_live.call.peer_id);
        g_live.call_room[0] = '\0';
        g_live.ai.target = AI_INFLIGHT;
        live_publish_locked();
        live_lock_release();

        live_ai_io_op_t op = {
            .kind = LIVE_CALL_DIAL,
            .biz_gen = gen,
            .rtc_gen = 0U,
            .online_gen = online,
            .wechat = wechat,
            .video = video,
            .dir = live_voip_direction(pair),
            .cs = cs,
            .cops = cops,
        };
        if (wechat) {
            op.handoff.has_opaque_ref = handoff->has_opaque_ref;
            op.handoff.opaque_ref = route;
            op.handoff.wechat_contact = handoff->wechat_contact;
        } else {
            memcpy(op.handoff.peer_id, peer_id, sizeof op.handoff.peer_id);
        }

        live_sess_queue_dial_owner(&op, timeout);
        live_sess_leave_operation();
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
        if (!g_live.ai.io_stopping && !live_sess_system_busy_locked() && g_live.cloud_online &&
            g_live.online_gen == handoff->online_gen &&
            g_live.has_cloud_ops && g_live.cloud_session != NULL &&
            g_live.cloud_ops.room_join != NULL && g_live.cloud_ops.room_assignment != NULL &&
            g_live.cloud_ops.room_connect != NULL && g_live.cloud_ops.rtc_start != NULL &&
            !live_sess_foreground_open_locked() && !g_live.fg_lease.active &&
            live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE) {
            online = g_live.online_gen;
            cs = g_live.cloud_session;
            cops = g_live.cloud_ops;
            gen = live_alloc_gen_locked();
            timeout = g_live.config.answer_timeout_ms < 10000U ? g_live.config.answer_timeout_ms : 10000U;
            ready = true;
        }
        live_lock_release();

        if (!ready) {
            live_sess_leave_operation();
            return;
        }
        if (live_sess_flush_pending_room_drain() == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            live_view_count_last_failures_locked();
            live_publish_locked();
            live_lock_release();
            live_sess_arm_drain_retry_owner();
            live_sess_room_log("drain", XIAOTAI_ERR_BUSY);
            live_sess_leave_operation();
            return;
        }

        const uint32_t mask = XIAOTAI_RESOURCE_AUDIO_IN | XIAOTAI_RESOURCE_AUDIO_OUT | XIAOTAI_RESOURCE_LINK;
        const xiaotai_lease_request_t room_req = {
            .name = "room",
            .generation = gen,
            .resources = mask,
            .may_preempt = true,
            .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
        };
        xiaotai_lease_key_t key = {0};
        if (xiaotai_lease_request(&room_req, &key) != XIAOTAI_OK) {
            live_sess_leave_operation();
            return;
        }
        xiaotai_lease_snapshot_t lsnap = {0};
        if (xiaotai_lease_snapshot(key, &lsnap) != XIAOTAI_OK || lsnap.held != mask || lsnap.pending != 0U) {
            if (lsnap.pending != 0U) (void)xiaotai_lease_cancel(key);
            else if (lsnap.held != 0U) (void)xiaotai_lease_confirm_return(key, lsnap.held);
            live_sess_leave_operation();
            return;
        }

        char session_id[33];
        live_sess_format_session_id(gen, session_id);
        uint64_t rtc_gen = 0U;
        live_lock_acquire();
        if (g_live.ai.io_stopping || live_sess_system_busy_locked() || !g_live.cloud_online ||
            g_live.online_gen != online ||
            live_sess_foreground_open_locked() || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE ||
            !live_view_room_step_locked(ROOM_START)) {
            live_lock_release();
            (void)xiaotai_lease_confirm_return(key, mask);
            live_sess_leave_operation();
            return;
        }
        /* Write room state and deadline BEFORE starting the one-shot timer. */
        rtc_gen = live_alloc_rtc_gen_locked(gen);
        g_live.fg_lease = (live_lease_t){.key = key, .mask = mask, .active = true, .granted = true};
        g_live.fg_lease_draining_rtc_gen = 0U;
        g_live.fg_rtc_gen = rtc_gen;
        g_live.fg_rtc_started = false;
        g_live.fg_has_access = false;
        g_live.room.mic_request = ROOM_JOIN_REQUEST;
        g_live.room.timer_id = 0U;
        g_live.room.deadline_us = xiaotai_time_us() + (int64_t)timeout * 1000;
        live_view_set_room_generation_locked(gen);
        live_view_set_room_elapsed_s_locked(0U);
        g_live.room.online = online;
        memcpy(g_live.room.session_id, session_id, sizeof g_live.room.session_id);
        live_view_set_room_code_locked(handoff->room_code);
        xiaotai_live_wipe(g_live.room.local_password, sizeof g_live.room.local_password);
        g_live.ai.target = AI_INFLIGHT;
        live_publish_locked();
        live_lock_release();

        uint32_t tid = 0U;
        if (xiaotai_timer_start(timeout, live_sess_room_timeout, (void *)(uintptr_t)rtc_gen, &tid) != XIAOTAI_OK) {
            live_lock_acquire();
            if (g_live.ai.target == AI_INFLIGHT) g_live.ai.target = AI_EMPTY;
            live_lock_release();
            live_sess_fail_room_owner(rtc_gen, "timer", XIAOTAI_ERR_NO_MEM);
            live_sess_leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.fg_rtc_gen == rtc_gen && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING) {
            g_live.room.timer_id = tid;
            tid = 0U;
        }
        live_lock_release();
        if (tid != 0U) {
            xiaotai_timer_cancel(tid);
            live_sess_leave_operation();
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

        const xiaotai_err_t qerr = live_sess_enqueue_ai_io(&op);
        xiaotai_live_wipe(&op, sizeof op);
        if (qerr != XIAOTAI_OK) {
            live_lock_acquire();
            if (g_live.ai.target == AI_INFLIGHT) g_live.ai.target = AI_EMPTY;
            live_lock_release();
            live_sess_fail_room_owner(rtc_gen, "join", qerr);
        } else {
            live_sess_arm_drain_retry_owner();
        }
        live_sess_leave_operation();
        return;
    }

    live_sess_leave_operation();
}

void live_sess_flush_pending_ai_handoff_target_owner(void)
{
    if (!live_sess_enter_operation()) return;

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
    if (ai_result_pending(g_live.ai.target)) {
        has_done = true;
        kind = g_live.ai.handoff_target_kind;
        biz_gen = g_live.ai.handoff_target_biz_gen;
        rtc_gen = g_live.ai.handoff_target_rtc_gen;
        online_gen = g_live.ai.handoff_target_online_gen;
        err = g_live.ai.handoff_target_err;
        stage = g_live.ai.handoff_target_stage;
        memcpy(call_room, g_live.ai.handoff_target_call_room, sizeof call_room);
        room = g_live.ai.handoff_target_room;
        access_ref = g_live.ai.handoff_target_access_ref;
        live_sess_clear_ai_handoff_target_locked();
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
    }
    live_lock_release();

    if (!has_done) {
        live_sess_leave_operation();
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
        const bool same_call_open = !g_live.ai.io_stopping && live_snap_locked()->call.generation == biz_gen &&
                                    live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE;
        const bool same_wx_live = wechat && same_call_open && live_snap_locked()->call_is_wechat && !live_snap_locked()->call.incoming &&
                                  g_live.cloud_online && g_live.online_gen == online_gen &&
                                  g_live.has_cloud_ops && cs != NULL &&
                                  (live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING ||
                                   live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING ||
                                   live_snap_locked()->call.state == XIAOTAI_UI_CALL_CONNECTING ||
                                   live_snap_locked()->call.state == XIAOTAI_UI_CALL_TALKING);
        still_valid = wechat ? same_wx_live
                             : (same_call_open && live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING &&
                                g_live.cloud_online && g_live.online_gen == online_gen &&
                                g_live.has_cloud_ops && cs != NULL);
        const bool expired = same_call_open && live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING &&
                             live_sess_deadline_expired(g_live.call.answer_deadline_us);
        if (expired) still_valid = false;
        if (!still_valid) {
            /* If the call is still holding its pre-acquired ③ lease (e.g. offline or
             * online_gen changed while dial was in-flight), release it cleanly! */
            release_stale_call = same_call_open;
            const bool peer_ended = live_snap_locked()->call.generation == biz_gen &&
                                    live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
                                    (live_snap_locked()->call.end_reason == XIAOTAI_UI_PEER_CANCEL ||
                                     live_snap_locked()->call.end_reason == XIAOTAI_UI_PEER_REJECT ||
                                     live_snap_locked()->call.end_reason == XIAOTAI_UI_PEER_HANGUP);
            const bool compensate = g_live_variant.account != ACCOUNT_REVOKED && !err && g_live.has_cloud_ops && cs;
            if (compensate && wechat && !peer_ended && cops.voip_cancel) {
                g_sess.cancel_pending = (live_sess_voip_attempt_t){cs, cops.voip_cancel, biz_gen};
                need_cancel_voip = true;
            } else if (compensate && !wechat && call_room[0] && cops.call_cancel) {
                need_cancel_device = true;
            }
        } else if (err == XIAOTAI_OK) {
            if (wechat) {
                g_sess.outgoing = (live_sess_voip_attempt_t){cs, cops.voip_cancel, biz_gen};
            } else if (call_room[0] && cops.rtc_start) {
                /* Resolve early peer signals before allocating or starting a call RTC. */
                for (unsigned i = 0; i < LIVE_DIAL_END_CAP; ++i) {
                    const live_dial_end_t *end = &g_live.call.dial_ends[i];
                    if (end->generation != biz_gen || end->online_gen != online_gen ||
                        strcmp(end->room, call_room)) continue;
                    const xiaotai_ui_call_reason_t reason = end->reason;
                    live_lock_release();
                    live_sess_finish_call_owner(biz_gen, reason, false);
                    live_sess_leave_operation();
                    return;
                }
                call_rtc = live_alloc_rtc_gen_locked(biz_gen);
                g_live.call.rtc_gen = call_rtc;
                live_copy_utf8(g_live.call_room, sizeof g_live.call_room, call_room);
                live_publish_locked();
            } else {
                err = XIAOTAI_ERR_INVALID_RESPONSE;
            }
        }
        live_lock_release();

        if (!still_valid) {
            if (release_stale_call) {
                live_sess_finish_call_owner(biz_gen, expired ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_CLOUD_FAILED, true);
            }
            if (need_cancel_voip && live_sess_flush_voip_cancel() == XIAOTAI_ERR_BUSY) {
                live_sess_arm_drain_retry_owner();
            }
            if (need_cancel_device) {
                live_sess_add_call_notice(LIVE_NOTICE_END, cs, cops.call_cancel, call_room);
                live_sess_start_call_notices();
            }
            live_sess_leave_operation();
            return;
        }
        if (err != XIAOTAI_OK) {
            live_sess_finish_call_owner(biz_gen, XIAOTAI_UI_CLOUD_FAILED, true);
            live_sess_leave_operation();
            return;
        }
        if (!wechat && call_rtc != 0U) {
            live_sess_start_target_rtc_owner(call_rtc);
        } else if (wechat) {
            /* Memo #1: voip_call has just released BUSINESS; if an early VOIP_ANSWERED
             * previously hit BUSY on voip_access, retry immediately now. */
            live_sess_retry_voip_access_owner();
        }
        live_sess_leave_operation();
        return;
    }

    if (kind == LIVE_AI_HANDOFF_ROOM_JOIN) {
        xiaotai_cloud_service_session *cs = NULL;
        xiaotai_live_cloud_ops_t cops = {0};
        bool still_valid = false;
        bool release_stale_room = false;
        bool version_ok = false;
        bool closed_during_join = false;

        live_lock_acquire();
        cs = g_live.cloud_session;
        cops = g_live.cloud_ops;
        const bool same_room_open = !g_live.ai.io_stopping &&
                                    live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING &&
                                    live_snap_locked()->room.generation == biz_gen &&
                                    g_live.fg_rtc_gen == rtc_gen;
        still_valid = same_room_open && !live_sess_system_busy_locked() &&
                      g_live.cloud_online && g_live.online_gen == online_gen &&
                      g_live.has_cloud_ops && cs != NULL && cops.rtc_start != NULL;
        if (!still_valid) {
            release_stale_room = same_room_open;
        } else if (err == XIAOTAI_OK) {
            closed_during_join = live_sess_room_id_closed_during_join_locked(rtc_gen, room.id);
            version_ok = !closed_during_join && room.version >= g_live.room.assignment_version;
            if (version_ok) {
                g_live.room.active = room;
                g_live.room.assignment_version = room.version;
                live_view_set_room_code_locked(room.code);
                g_live.fg_access_ref = access_ref;
                g_live.fg_has_access = true;
                g_live.fg_rtc_started = true;
                live_publish_locked();
            }
        }
        live_lock_release();

        if (!still_valid) {
            if (release_stale_room) {
                live_sess_fail_room_owner(rtc_gen, stage ? stage : "offline",
                                          err != XIAOTAI_OK ? err : XIAOTAI_ERR_INVALID_STATE);
            }
            live_sess_leave_operation();
            return;
        }
        if (err != XIAOTAI_OK || !version_ok) {
            live_sess_fail_room_owner(rtc_gen, closed_during_join ? "closed" : (stage ? stage : "join"),
                                      err != XIAOTAI_OK ? err : XIAOTAI_ERR_INVALID_STATE);
            live_sess_leave_operation();
            return;
        }
        live_sess_start_target_rtc_owner(rtc_gen);
        live_sess_leave_operation();
        return;
    }

    live_sess_leave_operation();
}

/* Retry only the transport start. The platform has already created the call or room. */
void live_sess_start_target_rtc_owner(uint64_t rtc_gen)
{
    live_lock_acquire();
    const bool call = g_live.call.rtc_gen == rtc_gen && live_snap_locked()->call.state == XIAOTAI_UI_CALL_DIALING;
    const bool room = g_live.fg_rtc_gen == rtc_gen && live_snap_locked()->room.state == XIAOTAI_UI_SESSION_CONNECTING;
    const uint64_t gen = live_snap_locked()->call.generation;
    xiaotai_cloud_service_session *cs = g_live.cloud_session;
    const xiaotai_live_cloud_ops_t ops = g_live.cloud_ops;
    char call_room[sizeof g_live.call_room] = {0};
    if (call) memcpy(call_room, g_live.call_room, sizeof call_room);
    const bool expired = call && live_sess_deadline_expired(g_live.call.answer_deadline_us);
    const bool valid = !g_live.ai.io_stopping && !live_sess_system_busy_locked() && g_live.cloud_online &&
                       g_live.has_cloud_ops && cs && ops.rtc_start && !expired &&
                       (!call || g_live.call.online == g_live.online_gen);
    live_lock_release();
    if (!call && !room) return;

    xiaotai_err_t err = XIAOTAI_ERR_INVALID_STATE;
    if (valid && live_sess_busy_can_run(LIVE_BUSY_START, rtc_gen)) {
        (void)live_sess_recheck_draining_rtc_owner();
        err = ops.rtc_start(cs, call ? XIAOTAI_CLOUD_SERVICE_RTC_LISTEN : XIAOTAI_CLOUD_SERVICE_RTC_DIAL, rtc_gen);
    }
    if (live_sess_busy_later_owner(LIVE_BUSY_START, rtc_gen, err)) return;
    if (room) live_sess_room_log("rtc", err);
    if (!err) {
        live_lock_acquire();
        live_sess_clear_older_draining_locked(rtc_gen);
        live_lock_release();
    } else if (call) {
        live_sess_add_call_notice(LIVE_NOTICE_END, cs, ops.call_cancel, call_room);
        live_sess_finish_call_owner(gen, expired ? XIAOTAI_UI_ANSWER_TIMEOUT : XIAOTAI_UI_CLOUD_FAILED, true);
        live_sess_start_call_notices();
    } else {
        live_sess_fail_room_owner(rtc_gen, "rtc", err);
    }
}

void live_sess_flush_pending_ai_handoff_owner(void)
{
    if (!live_sess_enter_operation()) return;

    bool has_done = false;
    bool restore_active = false;
    bool run_target = false;
    uint64_t old_rtc_gen = 0U;
    live_ai_handoff_t handoff = {0};

    live_lock_acquire();
    if (ai_result_pending(g_live.ai.reply)) {
        g_live.ai.reply = AI_EMPTY;
        const bool reply_failed = g_live.ai.handoff_reply_failed;
        g_live.ai.handoff_reply_failed = false;
        const bool ending_match = !g_live.ai.io_stopping &&
                                  live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING &&
                                  g_live.fg_rtc_gen != 0U &&
                                  (g_live.ai.transfer != AI_REPLY ||
                                   (live_snap_locked()->ai.generation == g_live.ai.handoff.biz_gen &&
                                    g_live.fg_rtc_gen == g_live.ai.handoff.rtc_gen));
        if (ending_match) {
            has_done = true;
            const bool cancelled = g_live.ai.transfer != AI_REPLY ||
                                   (g_live.ai.handoff_cancel_biz_gen != 0U &&
                                    g_live.ai.handoff_cancel_biz_gen == live_snap_locked()->ai.generation) ||
                                   g_live.ai.handoff.kind == LIVE_AI_HANDOFF_NONE;
            const bool remote_ended = g_live.ai.handoff_remote_ended ||
                                      (g_live.ai.handoff_remote_end_rtc_gen != 0U &&
                                       g_live.ai.handoff_remote_end_rtc_gen == g_live.fg_rtc_gen);
            const bool link_alive = !cancelled && !remote_ended &&
                                    g_live.cloud_online &&
                                    g_live.online_gen == g_live.ai.handoff.online_gen;
            if (reply_failed && link_alive) {
                restore_active = true;
                live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_ACTIVE);
                live_sess_clear_ai_handoff_locked();
                live_sess_cancel_rtc_drain_timer_if_idle_locked();
                live_publish_locked();
            } else {
                /* Either reply succeeded, OR AI_STOP/preemption cancelled, OR remote
                 * already ended/closed or went offline during ENDING: ALWAYS tear down
                 * AI to IDLE cleanly and NEVER bounce a dead session back to ACTIVE! */
                handoff = g_live.ai.handoff;
                old_rtc_gen = g_live.fg_rtc_gen;
                run_target = !reply_failed && link_alive;
                g_live.fg_rtc_gen = 0U;
                g_live.fg_rtc_started = false;
                g_live.fg_has_access = false;
                live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
                live_view_set_ai_elapsed_s_locked(0U);
                g_live.ai.start_us = 0;
                live_sess_clear_ai_protocol_locked();
                live_sess_clear_ai_handoff_locked();
                live_sess_cancel_rtc_drain_timer_if_idle_locked();
                live_publish_locked();
            }
        } else {
            live_sess_clear_ai_handoff_locked();
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
        }
    }
    live_lock_release();

    if (!has_done || restore_active) {
        xiaotai_live_wipe(&handoff, sizeof handoff);
        live_sess_leave_operation();
        return;
    }

    if (old_rtc_gen != 0U) {
        (void)live_sess_stop_pump_if_running(old_rtc_gen);
        (void)live_sess_stop_media_for_gen(old_rtc_gen);
        const xiaotai_err_t rtc_err = live_sess_stop_cloud_rtc(old_rtc_gen);
        if (rtc_err == XIAOTAI_ERR_BUSY) {
            live_lock_acquire();
            if (!g_live.ai.io_stopping) {
                g_live.draining_rtc_gen = old_rtc_gen;
                g_live.fg_lease_draining_rtc_gen = old_rtc_gen;
                if (run_target && g_live.cloud_online && g_live.online_gen == handoff.online_gen &&
                    g_live.call.handover_gen == 0U && live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE) {
                    g_live.ai.handoff = handoff;
                    g_live.ai.transfer = AI_DRAIN;
                }
            }
            live_lock_release();
            live_sess_arm_drain_retry_owner();
            xiaotai_live_wipe(&handoff, sizeof handoff);
            live_sess_leave_operation();
            return;
        }
        live_lock_acquire();
        if (g_live.draining_rtc_gen == old_rtc_gen) {
            g_live.draining_rtc_gen = 0U;
            live_sess_cancel_rtc_drain_timer_if_idle_locked();
        }
        if (g_live.ai.cancel_drain_rtc_gen == old_rtc_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
        live_lock_release();
        /* Release the higher-priority "ai" lease AFTER pump/media/RTC teardown
         * and BEFORE acquiring "room" or "call". */
        live_sess_lease_release_owner(&g_live.fg_lease);
        if (rtc_err != XIAOTAI_OK && rtc_err != XIAOTAI_ERR_INVALID_STATE) {
            xiaotai_live_wipe(&handoff, sizeof handoff);
            live_sess_leave_operation();
            return;
        }
    } else {
        live_sess_lease_release_owner(&g_live.fg_lease);
    }

    if (run_target) {
        live_sess_execute_ai_handoff_target_owner(&handoff);
    }
    xiaotai_live_wipe(&handoff, sizeof handoff);
    live_sess_leave_operation();
}
