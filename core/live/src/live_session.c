// SPDX-License-Identifier: MIT
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/cloud_ai_wire.h"
#include "xiaotai/port/mem.h"

/* ------------------------------------------- owner dispatch & events */

static void dispatch_action(const xiaotai_ui_request_t *req, bool external)
{
    switch (req->action) {
#if XIAOTAI_FEATURE_AI_TALK
    case XIAOTAI_UI_AI_START: {
        live_lock_acquire();
        const bool busy = live_sess_system_busy_locked() || live_snap_locked()->mic_muted != 0U;
        if (g_live.ai.transfer == AI_DRAIN) live_sess_clear_ai_handoff_locked();
        live_lock_release();
        if (!busy) live_sess_start_ai_owner();
        break;
    }
    case XIAOTAI_UI_AI_INTERRUPT:
        live_sess_ai_interrupt_action_owner(req->generation);
        break;
    case XIAOTAI_UI_AI_SUBMIT:
        live_sess_ai_submit_action_owner(req->generation);
        break;
    case XIAOTAI_UI_AI_STOP:
        live_sess_ai_stop_action_owner(req->generation);
        break;
#endif
#if CORE_ANY_CALL
    case XIAOTAI_UI_DIAL:
    case XIAOTAI_UI_VIDEO_DIAL:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
        live_lock_acquire();
        if (g_live.ai.transfer == AI_DRAIN) live_sess_clear_ai_handoff_locked();
        live_lock_release();
        live_sess_start_dial_owner(req->generation, req->value, req->action);
        break;
#endif
#if XIAOTAI_FEATURE_ROOM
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
        if (g_live.ai.transfer == AI_DRAIN) live_sess_clear_ai_handoff_locked();
        live_lock_release();
        const xiaotai_ui_room_invite_t *inv_ptr =
            (req->action == XIAOTAI_UI_ROOM_JOIN_INVITE || req->action == XIAOTAI_UI_ROOM_CREATE_PROTECTED)
                ? &req->invite
                : NULL;
        live_sess_start_room_owner(inv_ptr, rmode);
        break;
    }
#endif
#if CORE_ANY_CALL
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
#endif
#if XIAOTAI_FEATURE_VIDEO_CALL
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
        live_sess_call_camera_toggle_action_owner(req->generation);
        break;
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
        live_sess_call_video_rotate_action_owner(req->generation);
        break;
#endif
#if XIAOTAI_FEATURE_ROOM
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
#endif
#if XIAOTAI_FEATURE_LIVE_VIEW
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
            g_live.view.close == VIEW_OPEN) {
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
#endif

    default:
        live_sess_system_request_owner(req, external);
        break;
    }
}

void live_sess_dispatch_request_impl(const xiaotai_ui_request_t *req, bool external)
{
    if (req && live_action_disabled(req->action)) return;
#if XIAOTAI_FEATURE_AI_TALK
    if (req && req->action == XIAOTAI_UI_AI_STOP) {
        live_lock_acquire();
        if (g_live.ai.transfer == AI_REPLY && g_live.ai.handoff.biz_gen == req->generation) {
            g_live.ai.handoff_cancel_biz_gen = req->generation;
            g_live.ai.handoff.kind = LIVE_AI_HANDOFF_NONE;
            xiaotai_live_wipe(g_live.ai.handoff.room_password, sizeof g_live.ai.handoff.room_password);
        }
        live_lock_release();
    }
#endif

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

    dispatch_action(req, external);
}

void live_session_dispatch_request(const xiaotai_ui_request_t *req, bool external)
{
    if (req && live_action_disabled(req->action)) return;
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
            (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING || g_live.ai.transfer == AI_REPLY)) {
            g_live.ai.handoff_remote_ended = true;
            g_live.ai.handoff_remote_end_rtc_gen = ev->generation;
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
         (g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == ev->generation))) {
        if (!g_live.ai.io_stopping && g_live.ai.end_stop_rtc_gen == ev->generation) {
            live_lock_release();
            return;
        }
        const bool finish_view = g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == ev->generation;
        const bool release_fg = !finish_view && g_live.fg_lease.active &&
                                g_live.fg_lease_draining_rtc_gen == ev->generation;
        const bool release_call = !finish_view && g_live.call.lease.active &&
                                  g_live.call.lease_draining_rtc_gen == ev->generation;
        const bool answer_priority = !finish_view &&
                                     live_sess_answer_handover_ready_locked();
        if (answer_priority && g_live.ai.transfer == AI_DRAIN) {
            live_sess_clear_ai_handoff_locked();
        }
        const bool wait_ai_handoff = !finish_view && !answer_priority && !g_live.ai.io_stopping &&
                                     g_live.ai.transfer == AI_DRAIN &&
                                     g_live.ai.handoff.rtc_gen == ev->generation;
        const bool retry_answer = !finish_view && g_live.call.lease_retry;
        const bool check_sys = !finish_view && !g_live.ai.io_stopping && g_live.sys_pending != SYS_IDLE;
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
                if (!g_live.ai.io_stopping && g_live.view.close == VIEW_DRAINING && g_live.fg_rtc_gen == ev->generation) {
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
                if (!g_live.ai.io_stopping && g_live.ai.transfer == AI_DRAIN &&
                    g_live.ai.handoff.rtc_gen == ev->generation) {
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
            if (!g_live.ai.io_stopping && g_live.call.handover_gen != 0U && !g_live.call.handover_defer &&
                live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING &&
                g_live.call.handover_gen == live_snap_locked()->call.generation) {
                live_sess_clear_ai_handoff_locked();
                if (g_live.call.lease.active && g_live.call.lease.granted) {
                    complete_ans = true;
                    ans_gen = g_live.call.handover_gen;
                } else {
                    need_retry_ans = true;
                }
            } else if (g_live.ai.transfer == AI_DRAIN && g_live.ai.handoff.rtc_gen == ev->generation) {
                if (!g_live.ai.io_stopping && g_live.cloud_online &&
                    g_live.online_gen == g_live.ai.handoff.online_gen &&
                    live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE &&
                    (probe == XIAOTAI_OK || probe == XIAOTAI_ERR_INVALID_STATE)) {
                    handoff = g_live.ai.handoff;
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

#if CORE_ANY_CALL
    if (live_sess_call_on_rtc_event_locked(ev)) return;
#endif
#if XIAOTAI_FEATURE_AI_TALK
    if (live_sess_ai_on_rtc_event_locked(ev)) return;
#endif
#if XIAOTAI_FEATURE_ROOM
    if (live_sess_room_on_rtc_event_locked(ev)) return;
#endif
#if XIAOTAI_FEATURE_LIVE_VIEW
    if (live_sess_view_on_rtc_event_locked(ev)) return;
#endif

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
#if CORE_ANY_CALL
    if (signal.kind == XIAOTAI_CLOUD_SERVICE_RTC_CALL_CONFIRMED) {
        if (!signal.result && memchr(signal.room_id, 0, sizeof signal.room_id))
            live_sess_call_on_rtc_signal(&signal);
    }
#endif
#if XIAOTAI_FEATURE_ROOM
    if (signal.kind == XIAOTAI_CLOUD_SERVICE_RTC_JOIN_RESULT ||
        signal.kind == XIAOTAI_CLOUD_SERVICE_RTC_MIC_RESULT ||
        signal.kind == XIAOTAI_CLOUD_SERVICE_RTC_MEMBERS_CHANGED) {
        live_sess_room_on_rtc_signal(&signal);
    }
#endif
}

void live_session_on_rtc_command(const xiaotai_cloud_service_rtc_command_event *ev)
{
#if XIAOTAI_FEATURE_AI_TALK
    live_sess_flush_pending_ai_fail_owner();
    live_sess_flush_pending_ai_handoff_owner();
    live_sess_flush_pending_ai_handoff_target_owner();
    live_sess_flush_pending_view_io_owner();
    if (!ev || ev->generation == 0U) {
        live_diag_count_stale();
        return;
    }
    if (!xiaotai_cloud_ai_is_command(ev->word)) {
        return;
    }
    live_sess_ai_on_rtc_command(ev);
#else
    (void)ev;
#endif
}

/* --------------------------------- async owner posting for event injection */

#if CORE_DEVICE_CALL
static void call_signal_job(void *ctx)
{
    xiaotai_cloud_service_call_signal *copy = (xiaotai_cloud_service_call_signal *)ctx;
    live_session_on_call_signal(copy);
    xiaotai_mem_free(copy);
}
#endif
#if CORE_RTC
static void rtc_event_job(void *ctx)
{
    xiaotai_cloud_service_rtc_event *copy = (xiaotai_cloud_service_rtc_event *)ctx;
    live_session_on_rtc_event(copy);
    xiaotai_mem_free(copy);
}
#endif
#if XIAOTAI_FEATURE_AI_TALK
static void rtc_command_job(void *ctx)
{
    xiaotai_cloud_service_rtc_command_event *copy = (xiaotai_cloud_service_rtc_command_event *)ctx;
    live_session_on_rtc_command(copy);
    xiaotai_live_wipe(copy, sizeof(*copy));
    xiaotai_mem_free(copy);
}
#endif

xiaotai_err_t xiaotai_live_feed_call_signal(const xiaotai_cloud_service_call_signal *signal)
{
    if (!signal) return XIAOTAI_ERR_INVALID_ARG;
#if CORE_DEVICE_CALL
    if (!live_call_signal_enabled(signal)) return XIAOTAI_ERR_NOT_SUPPORTED;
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
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_live_feed_rtc_event(const xiaotai_cloud_service_rtc_event *event)
{
    if (!event) return XIAOTAI_ERR_INVALID_ARG;
#if CORE_RTC
    if (event->generation != 0U &&
        (event->state == XIAOTAI_CLOUD_SERVICE_RTC_ENDED || event->state == XIAOTAI_CLOUD_SERVICE_RTC_CLOSED)) {
        live_lock_acquire();
        if (g_live.fg_rtc_gen == event->generation &&
            (live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ENDING || g_live.ai.transfer == AI_REPLY)) {
            g_live.ai.handoff_remote_ended = true;
            g_live.ai.handoff_remote_end_rtc_gen = event->generation;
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
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_live_feed_rtc_command(const xiaotai_cloud_service_rtc_command_event *event)
{
    if (!event) return XIAOTAI_ERR_INVALID_ARG;
#if XIAOTAI_FEATURE_AI_TALK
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
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}

xiaotai_err_t xiaotai_live_complete_handover(uint64_t generation, xiaotai_err_t result)
{
    if (generation == 0U) return XIAOTAI_ERR_INVALID_ARG;
#if CORE_ANY_CALL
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
#else
    (void)result;
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
