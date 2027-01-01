// SPDX-License-Identifier: MIT
#include "live_local_runtime.h"
#include "live_ota.h"

#include "xiaotai/port/log.h"

/* Revocation never enters the reprovision/reset state machine. Preserve
 * device settings, owner registration, monotonic IDs and deferred drains. */
void live_sess_revoke_owner(void)
{
    if (!live_sess_enter_operation()) return;
    live_lock_acquire();
    const xiaotai_ui_call_t call = live_snap_locked()->call;
    const uint64_t media = g_live.media_gen;
    const bool foreground = live_sess_foreground_open_locked() || g_live.fg_lease.active;
    live_sess_cancel_waiting_locked();
    /* Retire routes locally. Neither a denial nor cancellation may be
     * sent on behalf of an account that has just been revoked. */
    g_sess.incoming = (live_sess_voip_rejection_t){0};
    g_sess.outgoing = (live_sess_voip_attempt_t){0};
    g_sess.cancel_pending = (live_sess_voip_attempt_t){0};
    xiaotai_live_wipe(g_sess.reject_pending, sizeof g_sess.reject_pending);
    xiaotai_live_wipe(g_sess.reject_deadline_us, sizeof g_sess.reject_deadline_us);
    live_sess_cancel_passive_view_timer_locked();
    live_sess_clear_ai_handoff_locked();
    live_sess_clear_ai_handoff_target_locked();
    g_live_variant.login = g_live_variant.revoked_login = 0;
    g_live.room.online = 0;
    g_live.room.assignment_version = 0;
    g_live.room.drain = 0;
    xiaotai_live_wipe(&g_live.room.drain_link, sizeof g_live.room.drain_link);
    g_live.room.exit_policy = ROOM_RELEASE_ASSIGNMENT;
    g_live.contacts_refresh = 0;
    g_live.has_wechat = false;
    g_live.wechat_entry_count = g_live.guide = 0;
    xiaotai_live_wipe(&g_live.held_start, sizeof g_live.held_start);
    xiaotai_live_wipe(g_live.devices, sizeof g_live.devices);
    xiaotai_live_wipe(g_live.wechats, sizeof g_live.wechats);
    xiaotai_live_wipe(&g_live.first_wechat, sizeof g_live.first_wechat);
    xiaotai_live_wipe(&g_live.left_out_devices, sizeof g_live.left_out_devices);
    xiaotai_live_wipe(&g_live.left_out_wechats, sizeof g_live.left_out_wechats);
    xiaotai_live_wipe(g_live.busy, sizeof g_live.busy);
    xiaotai_live_wipe(g_live.queue, sizeof g_live.queue);
    g_live.q_head = g_live.q_count = 0;
    g_live.queued_dial.ai_gen = 0;
#if LIVE_LOCAL_WORKERS
    g_live_variant.queued_mic = g_live_variant.queued_camera = 0;
    g_live_variant.profile_pending = false;
    xiaotai_live_wipe(&g_live_variant.station_profile, sizeof g_live_variant.station_profile);
#endif
    live_lock_release();

    /* Stop local capture/playback before any asynchronous unsubscribe. */
    live_guide_cancel_owner();
    live_ring_stop_owner();
    if (media) {
        (void)live_sess_stop_pump_if_running(media);
        (void)live_sess_stop_media_for_gen(media);
    }
    live_sess_drop_call_notices();
    live_local_sound_pause();
    live_watch_relinquish_owner();
    live_sess_cancel_pending_fg_owner(false);
    live_sess_cancel_pending_dial_owner(false);
    if (call.state != XIAOTAI_UI_CALL_IDLE)
        live_sess_finish_call_owner(call.generation, XIAOTAI_UI_LOCAL_HANGUP, true);
    if (foreground) (void)live_sess_teardown_fg_activity_owner();
    live_lock_acquire();
    xiaotai_live_wipe(&g_live.fg_access_ref, sizeof g_live.fg_access_ref);
    xiaotai_live_wipe(&g_live.call.access_ref, sizeof g_live.call.access_ref);
    xiaotai_live_wipe(&g_live.call.info_ref, sizeof g_live.call.info_ref);
    xiaotai_live_wipe(g_live.call_room, sizeof g_live.call_room);
    xiaotai_live_wipe(g_live.call.peer_id, sizeof g_live.call.peer_id);
    xiaotai_live_wipe(&g_live.call.dial_target, sizeof g_live.call.dial_target);
    xiaotai_live_wipe(&g_live.call.last_incoming, sizeof g_live.call.last_incoming);
    live_view_set_call_locked(&(xiaotai_ui_call_t){0});
    live_publish_locked();
    live_lock_release();
#if LIVE_LOCAL_WORKERS
    /* The identity epoch has advanced. This tick revokes consent, drops
     * recordings/results and schedules the hardware path's asynchronous stop. */
    live_observation_tick_owner();
#elif defined(XT_LIVE_WAKE)
    live_local_tick();
#endif
    live_sess_leave_operation();
}

void live_sess_cancel_sys_pending_timer_locked(void)
{
    if (g_live.sys_pending_timer_id != 0U) {
        xiaotai_timer_cancel(g_live.sys_pending_timer_id);
        g_live.sys_pending_timer_id = 0U;
    }
    g_live.sys_pending_deadline_us = 0;
}

bool live_sess_system_busy_locked(void)
{
    return live_ota_held_locked() || g_live.system_action != SYS_IDLE ||
           g_live.sys_pending != SYS_IDLE;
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
    system_action_t kind = SYS_IDLE;
    xiaotai_err_t (*fn)(void *ctx) = NULL;
    void *ctx = NULL;
    bool need_arm = false;

    live_lock_acquire();
    if (g_live.ai.io_stopping || g_live.sys_pending == SYS_IDLE) {
        live_lock_release();
        return;
    }
    const bool converged = system_drain_converged_locked();
    const bool expired = g_live.sys_pending_deadline_us > 0 &&
                         live_sess_deadline_expired(g_live.sys_pending_deadline_us);
    const bool rejecting = !converged && expired &&
        (g_live.call.notice_running[LIVE_NOTICE_REJECT] || live_sess_has_voip_rejection_locked());
    if (system_wait(converged, expired, rejecting)) {
        need_arm = (g_live.sys_pending_timer_id == 0U);
        live_lock_release();
        if (need_arm) {
            uint32_t tid = 0U;
            if (xiaotai_timer_start(LIVE_SYS_DRAIN_TIMEOUT_MS, on_sys_pending_timeout, NULL, &tid) == XIAOTAI_OK) {
                live_lock_acquire();
                if (!g_live.ai.io_stopping && g_live.sys_pending != SYS_IDLE &&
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
    g_live.sys_pending = SYS_IDLE;
    live_sess_cancel_sys_pending_timer_locked();
    if (kind == SYS_REPROVISION) fn = g_live_variant.system_hooks.reprovision;
    else if (kind == SYS_FACTORY_RESET) fn = g_live_variant.system_hooks.factory_reset;
    ctx = g_live_variant.system_hooks.ctx;
    live_sess_cancel_rtc_drain_timer_if_idle_locked();
    live_lock_release();
    live_sess_warn_call_notices("system action");

    if (!fn) {
        live_lock_acquire();
        if (!g_live.ai.io_stopping) {
            g_live.system_action = system_finish(g_live.system_action, kind);
            live_publish_locked();
        }
        live_lock_release();
        live_sess_schedule_passive_view_reconcile();
        return;
    }

    if (kind == SYS_REPROVISION) {
        const xiaotai_err_t rerr = fn(ctx);
        if (rerr != XIAOTAI_OK) {
            XIAOTAI_LOGW(LIVE_TAG, "reprovision failed: err=%d", (int)rerr);
        } else {
            XIAOTAI_LOGI(LIVE_TAG, "reprovision triggered");
        }
        live_lock_acquire();
        if (!g_live.ai.io_stopping) {
            g_live.system_action = system_finish(g_live.system_action, SYS_REPROVISION);
            if (rerr != XIAOTAI_OK) live_view_count_last_failures_locked();
            live_publish_locked();
        }
        live_lock_release();
        live_sess_schedule_passive_view_reconcile();
    } else if (kind == SYS_FACTORY_RESET) {
        const xiaotai_err_t ferr = fn(ctx);
        if (ferr != XIAOTAI_OK) {
            XIAOTAI_LOGE(LIVE_TAG, "factory reset trigger failed: err=%d", (int)ferr);
            live_lock_acquire();
            if (!g_live.ai.io_stopping) {
                g_live.system_action = system_finish(g_live.system_action, SYS_FACTORY_RESET);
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

void live_sess_system_request_owner(const xiaotai_ui_request_t *req, bool external)
{
    switch (req->action) {
    case XIAOTAI_UI_SET_OUTPUT: {
        const unsigned pct = req->value > 100U ? 100U : req->value;
        const bool muted = req->muted != 0U;
        live_lock_acquire();
        const xiaotai_live_system_hooks_t hooks = g_live_variant.system_hooks;
        live_lock_release();
        if (live_apply_output_owner(pct, muted) && hooks.on_setting_changed) {
            (void)hooks.on_setting_changed(XIAOTAI_UI_SETTING_VOLUME, pct, hooks.ctx);
            (void)hooks.on_setting_changed(XIAOTAI_UI_SETTING_SPEAKER_ENABLED, !muted, hooks.ctx);
        }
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
            shooks = g_live_variant.system_hooks;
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
        if (!live_sess_system_busy_locked()) shooks = g_live_variant.system_hooks;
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
    case XIAOTAI_UI_REPROVISION:
    case XIAOTAI_UI_FACTORY_RESET: {
        const system_action_t action = req->action == XIAOTAI_UI_FACTORY_RESET ?
                                       SYS_FACTORY_RESET : SYS_REPROVISION;
        live_lock_acquire();
        const bool supported = action == SYS_FACTORY_RESET ? g_live_variant.system_hooks.factory_reset != NULL :
            g_live_variant.system_hooks.reprovision != NULL && live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE;
        if (g_live.ai.io_stopping || !supported || !system_admit(g_live.system_action, action) ||
            !system_admit(g_live.sys_pending, action)) {
            live_lock_release();
            live_diag_count_stale();
            break;
        }
        g_live.system_action = action;
        g_live.sys_pending = action;
        g_live.sys_pending_deadline_us = xiaotai_time_us() + (int64_t)LIVE_SYS_DRAIN_TIMEOUT_MS * 1000LL;
        live_sess_clear_ai_handoff_locked();
        live_sess_cancel_passive_view_timer_locked();
        const uint8_t call_state = live_snap_locked()->call.state;
        const uint64_t call_gen = live_snap_locked()->call.generation;
        /* Passive and draining views retain their lease until teardown finishes. */
        const bool has_view = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE ||
                              view_is_standby(g_live.view.role) || g_live.view.close != VIEW_OPEN;
        const bool has_fg = !has_view && (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
                                          live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
                                          g_live.fg_lease.active);
        live_publish_locked();
        live_lock_release();
        live_guide_cancel_owner();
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
