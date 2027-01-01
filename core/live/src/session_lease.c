// SPDX-License-Identifier: MIT
#include "live_local_runtime.h"
#include "live_policy.h"

#include <string.h>

static bool lease_key_eq(xiaotai_lease_key_t a, xiaotai_lease_key_t b)
{
    return a.id != 0U && a.id == b.id && a.generation == b.generation;
}

static void release_lease_owner(live_lease_t *slot)
{
    if (!slot) return;
    xiaotai_lease_key_t key = {.id = 0};
    bool active = false;
    live_lock_acquire();
    if (slot->active && slot->key.id != 0U && slot->key.generation != 0U) {
        key = slot->key;
        active = true;
    }
    *slot = (live_lease_t){.key = {.id = 0}};
    if (slot == &g_live.fg_lease) g_live.fg_lease_draining_rtc_gen = 0U;
    else if (slot == &g_live.call.lease) g_live.call.lease_draining_rtc_gen = 0U;
    live_lock_release();
    if (!active || !xiaotai_framework_active() || !xiaotai_on_owner()) return;

    xiaotai_lease_snapshot_t snap = {.pending = 0};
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
    should_reconcile = !g_live.ai.io_stopping &&
                       live_snap_locked()->binding.state == XIAOTAI_UI_BOUND &&
                       g_live.cloud_online &&
                       !view_is_standby(g_live.view.role) &&
                       !g_live.view.backoff_on_drain &&
                       g_live.view.passive_retry_timer_id == 0U &&
                       !live_sess_system_busy_locked();
    live_lock_release();
    if (should_reconcile) {
        live_sess_schedule_passive_view_reconcile();
    }
}

void live_sess_lease_release_owner(live_lease_t *slot)
{
    release_lease_owner(slot);
#if XIAOTAI_FEATURE_ROOM
    if (slot != &g_live.call.lease || !xiaotai_on_owner()) return;
    /* Wait for the call's final RTC drain. Resume once, without preempting
     * another activity or polling for a new assignment. */
    live_lock_acquire();
    const bool resume = g_live.call.resume_online && g_xiaotai_product_policy.call_policy.resume_room_after_call &&
        g_live.call.resume_online == g_live.online_gen &&
        g_live.cloud_online && !g_live.ai.io_stopping && g_live_variant.account != ACCOUNT_REVOKED &&
        live_snap_locked()->binding.state == XIAOTAI_UI_BOUND && !live_sess_system_busy_locked() &&
        live_snap_locked()->call.state == XIAOTAI_UI_CALL_IDLE && !live_sess_foreground_open_locked() &&
        !g_live.draining_rtc_gen && !g_live.pending_fg.lease.active && !g_live.call.pending_dial.active;
    if (!resume) live_clear_resume_locked();
    live_lock_release();
    if (resume) {
        /* A non-preempting resume either consumes the assignment synchronously
         * or aborts before selection (missing ops, drain or lease conflict). */
        live_sess_start_room_owner(NULL, LIVE_ROOM_START_RESUME);
        live_lock_acquire();
        live_clear_resume_locked();
        live_lock_release();
    }
#endif
}

bool live_sess_fg_lease_usable_owner(void)
{
    xiaotai_lease_key_t key = {.id = 0};
    xiaotai_lease_key_t media_key = {.id = 0};
    bool ok = false;
    bool has_media = false;
    live_lock_acquire();
    if (g_live.fg_lease.active && g_live.fg_lease.granted &&
        !g_live.fg_lease.returning && !g_live.fg_lease.reclaimed) {
        key = g_live.fg_lease.key;
        ok = true;
    }
    if (ok && g_live.view.media_lease.active) {
        if (!g_live.view.media_lease.granted || g_live.view.media_lease.returning ||
            g_live.view.media_lease.reclaimed) {
            ok = false;
        } else {
            media_key = g_live.view.media_lease.key;
            has_media = true;
        }
    }
    live_lock_release();
    if (!ok || !xiaotai_framework_active() || !xiaotai_on_owner()) return false;
    xiaotai_lease_snapshot_t snap = {.pending = 0};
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
        xiaotai_lease_snapshot_t msnap = {.pending = 0};
        if (xiaotai_lease_snapshot(media_key, &msnap) != XIAOTAI_OK) return false;
        if (msnap.returning != 0U || msnap.recovering != 0U || msnap.held == 0U) {
            live_lock_acquire();
            if (g_live.view.media_lease.active && lease_key_eq(g_live.view.media_lease.key, media_key)) {
                if (msnap.returning != 0U) g_live.view.media_lease.returning = true;
                if (msnap.recovering != 0U) g_live.view.media_lease.reclaimed = true;
            }
            live_lock_release();
            return false;
        }
    }
    return true;
}

void live_sess_cancel_pending_fg_owner(bool count_failure)
{
    live_lease_t lease = {.key = {.id = 0}};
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
        g_live.call.pending_dial = (live_pending_dial_t){.active = false};
        had = true;
        live_publish_locked();
    }
    live_lock_release();
    if (had) {
        live_sess_lease_release_owner(&g_live.call.lease);
        if (publish_failure && gen != 0U) live_sess_publish_dial_failure(gen);
    }
}

static bool end_room_locked(bool stopping, bool revoked)
{
    if (g_live.call.handover_gen && g_live.call.handover_gen == live_snap_locked()->call.generation &&
        live_snap_locked()->call.state == XIAOTAI_UI_CALL_ANSWERING &&
        g_live.room.phase == ROOM_ACTIVE && g_live.room.active.assigned &&
        g_live.room.online == g_live.online_gen && !stopping && !revoked && g_live.cloud_online) {
        /* Keep the interrupted assignment identifiable for cloud changes
         * during the call, even when reconnecting requires a user action. */
        g_live.call.resume_room = g_live.room.active;
        g_live.call.resume_online = g_live.online_gen;
        g_live.room.exit_policy = ROOM_KEEP_ASSIGNMENT;
    }
    const bool preserve_assignment = g_live.room.exit_policy == ROOM_KEEP_ASSIGNMENT;
    g_live.room.exit_policy = ROOM_RELEASE_ASSIGNMENT;
    char saved_code[8] = {0};
    if (preserve_assignment) {
        memcpy(saved_code, live_snap_locked()->room_code, sizeof saved_code);
    }
    (void)live_view_room_step_locked(ROOM_END);
    live_view_set_room_elapsed_s_locked(0U);
    g_live.room.start_us = 0;
    g_live.fg_has_access = false;
    live_sess_clear_room_private_locked();
    if (preserve_assignment) {
        live_view_restore_room_code_locked(saved_code);
    }
    return preserve_assignment;
}

live_sess_fg_cleanup_t live_sess_teardown_fg_activity_owner(void)
{
    live_sess_fg_cleanup_t cleanup = {.cloud = XIAOTAI_OK};
    uint64_t biz_gen = 0U;
    uint64_t rtc_gen = 0U;
    bool rtc_started = false;
    bool was_room = false;
    bool preserve_assignment = false;
    bool stopping = false;
    xiaotai_cloud_service_room room_copy = {.id = ""};
    xiaotai_cloud_service_link link_copy = {.room = {.id = ""}};

    xiaotai_cloud_service_session *cs = NULL;
    xiaotai_live_cloud_ops_t cops = {.ai_access = NULL};
    bool has_cloud = false;

    live_lock_acquire();
    if (live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) ||
        g_live.view.close != VIEW_OPEN) {
        live_lock_release();
        live_sess_begin_view_teardown_owner();
        return cleanup;
    }
    cs = g_live.cloud_session;
    cops = g_live.cloud_ops;
    has_cloud = g_live.has_cloud_ops && cs != NULL;
    stopping = g_live.ai.io_stopping;
    const bool revoked = g_live_variant.account == ACCOUNT_REVOKED;
    rtc_gen = g_live.fg_rtc_gen;
    rtc_started = g_live.fg_rtc_started;
    const bool guarded = live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
    if (guarded) {
        ++g_sess.view_depth;
        /* Remote closure, command failure and system teardown bypass the
         * explicit leave handler. Revoke uplink before publishing ROOM_END.
         * The owner serializes teardown. Never wait on a loan under live_lock. */
        if (rtc_gen && g_live.room.phase != ROOM_LEAVING &&
            live_snap_locked()->room.state == XIAOTAI_UI_SESSION_ACTIVE) {
            const xiaotai_live_media_ops_t media = *live_media_ops();
            live_lock_release();
            if (media.set_capture) (void)media.set_capture(rtc_gen, false);
            live_lock_acquire();
        }
    }
    g_live.fg_rtc_gen = 0U;
    g_live.fg_rtc_started = false;
    if (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE) {
        live_sess_hold_final_audio_locked(rtc_gen);
        biz_gen = live_snap_locked()->ai.generation;
        if (rtc_gen != 0U && rtc_started && worker_live(g_live.ai.worker)) {
            g_live.ai.cancel_drain_rtc_gen = rtc_gen;
        }
        live_view_set_ai_state_locked(XIAOTAI_UI_SESSION_IDLE);
        live_view_set_ai_elapsed_s_locked(0U);
        g_live.ai.start_us = 0;
        g_live.fg_has_access = false;
        live_sess_clear_ai_protocol_locked();
        live_sess_clear_ai_handoff_locked();
    } else if (live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE) {
        biz_gen = live_snap_locked()->room.generation;
        was_room = true;
        room_copy = g_live.room.active;
        link_copy.room = g_live.room.active;
        memcpy(link_copy.session_id, g_live.room.session_id, sizeof link_copy.session_id);
        preserve_assignment = end_room_locked(stopping, revoked);
    }
    if (biz_gen != 0U) live_publish_locked();
    live_lock_release();

    if (rtc_gen != 0U) {
        cleanup.pump = live_sess_stop_pump_if_running(rtc_gen);
        cleanup.media = live_sess_stop_media_for_gen(rtc_gen);
    }
    xiaotai_err_t left_err = XIAOTAI_OK;
    xiaotai_err_t leave_err = XIAOTAI_OK;
    if (was_room && has_cloud && !revoked && room_copy.id[0] != '\0') {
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
            if (g_live.ai.cancel_drain_rtc_gen == rtc_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
            if (g_live.call.handover_gen != 0U) g_live.call.handover_drain_err = rtc_err;
        } else {
            if (g_live.draining_rtc_gen == rtc_gen) {
                g_live.draining_rtc_gen = 0U;
                live_sess_cancel_rtc_drain_timer_if_idle_locked();
            }
            if (g_live.ai.cancel_drain_rtc_gen == rtc_gen) g_live.ai.cancel_drain_rtc_gen = 0U;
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
    check_sys = !g_live.ai.io_stopping && g_live.sys_pending != SYS_IDLE;
    live_lock_release();
    if (check_sys) live_sess_try_complete_pending_system_action_owner();
    return cleanup;
}

/* Owner only. Ignore a passive listener and sensor capture, never a
 * connected controller, playback, a promotion or an unrelated lease. */
bool live_sess_background_only_locked(void)
{
    if (live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE ||
        live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE ||
        g_live.view.role == VIEW_CONTROL_CONNECTED || g_live.view.close != VIEW_OPEN ||
        g_live.pending_fg.lease.active || g_live.call.pending_dial.active ||
        g_live.view.media_lease.active || g_live.held_start.active || g_live.draining_rtc_gen ||
        g_live.fg_lease_draining_rtc_gen || live_sess_has_pending_view_io_locked()) return false;
    if (xiaotai_lease_idle()) return !g_live.fg_lease.active;

    uint32_t passive = live_watch_passive_mask_owner();
    if (g_live.fg_lease.active) {
        xiaotai_lease_snapshot_t snap;
        if (g_live.view.role != VIEW_STANDBY || xiaotai_lease_snapshot(g_live.fg_lease.key, &snap) ||
            snap.held != XIAOTAI_RESOURCE_LINK || snap.pending || snap.returning || snap.recovering)
            return false;
        passive |= XIAOTAI_RESOURCE_LINK;
    }
    if (!passive) return false;

    /* The ledger exposes individual keys, not a global mask. Verify the
     * remaining resources in one non-preempting owner turn and return them
     * immediately. Any contention or admission failure means busy. */
    const xiaotai_lease_request_t check = {
        .name = "idle", .generation = g_live.online_gen ? g_live.online_gen : 1U,
        .resources = XIAOTAI_LEASE_ALL & ~passive,
        .may_preempt = false, .deadline_us = xiaotai_time_us() + LIVE_LEASE_HANDOFF_TIMEOUT_US,
    };
    xiaotai_lease_key_t key;
    return !xiaotai_lease_request(&check, &key) && !xiaotai_lease_confirm_return(key, check.resources);
}

bool live_sess_foreground_open_locked(void)
{
    return live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
           live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE ||
           view_is_standby(g_live.view.role) || g_live.view.close != VIEW_OPEN ||
           live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
}

bool live_sess_session_open_locked(void)
{
#ifdef XT_LIVE_WAKE
    /* A healthy passive listener can coexist with standby LINK. Teardown
     * must also fence its input lease and any pending timer cancellation. */
    if (g_live_variant.wake_cancel || ((g_live.ai.io_stopping || g_live_variant.local_stopping ||
        g_live_variant.account == ACCOUNT_REVOKED) && live_watch_owned_locked())) return true;
#endif
    return live_sess_foreground_open_locked() || live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE ||
           g_live.pending_fg.lease.active || g_live.call.pending_dial.active ||
           g_live.fg_lease.active || g_live.view.media_lease.active || g_live.call.lease.active;
}

/* Unified XIAOTAI_EVENT_LEASE_CHANGED handler on the framework owner task. */
void live_session_on_lease_event(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    if (!event || !event->data || event->size != sizeof(xiaotai_lease_event_t)) return;
    if (!live_sess_enter_operation()) return;

    const xiaotai_lease_event_t ev = *(const xiaotai_lease_event_t *)event->data;
    live_watch_lease_owner(&ev);

    switch (ev.change) {
    case XIAOTAI_LEASE_GRANTED: {
        bool promote_fg = false;
        live_pending_fg_t pfg = {.kind = LIVE_PENDING_FG_NONE};
        bool promote_dial = false;
        live_pending_dial_t pdial = {.active = false};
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
                g_live.call.pending_dial = (live_pending_dial_t){.active = false};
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
            xiaotai_lease_snapshot_t snap = {.pending = 0};
            const bool usable = xiaotai_lease_snapshot(pfg.lease.key, &snap) == XIAOTAI_OK &&
                                snap.held == pfg.lease.mask && snap.pending == 0U && snap.returning == 0U;
            bool sys_busy = false;
            live_lock_acquire();
            sys_busy = g_live.ai.io_stopping || live_sess_system_busy_locked();
            if (usable && !sys_busy) {
                g_live.fg_lease = pfg.lease;
                g_live.fg_lease.granted = true;
                g_live.fg_lease_draining_rtc_gen = 0U;
            } else if (pfg.kind == LIVE_PENDING_FG_AI && !g_live.ai.io_stopping) {
                live_view_ai_start_error_locked(XIAOTAI_UI_AI_START_ERROR_RESOURCE);
                live_publish_locked();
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
            xiaotai_lease_snapshot_t snap = {.pending = 0};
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
            fg_is_view = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) ||
                         g_live.view.close != VIEW_OPEN;
            fg_is_open = live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
                         live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
            fg_is_draining = g_live.fg_lease_draining_rtc_gen != 0U &&
                             g_live.draining_rtc_gen == g_live.fg_lease_draining_rtc_gen;
        } else if (g_live.view.media_lease.active && lease_key_eq(g_live.view.media_lease.key, ev.key)) {
            g_live.view.media_lease.returning = true;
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
            /* Local cancellation already detached the pending key. A matching
             * cancellation here is an external denial of the reservation. */
            if (g_live.pending_fg.kind == LIVE_PENDING_FG_AI)
                live_view_ai_start_error_locked(timed_out ? XIAOTAI_UI_AI_START_ERROR_TIMEOUT
                                                       : XIAOTAI_UI_AI_START_ERROR_RESOURCE);
            xiaotai_live_wipe(&g_live.pending_fg, sizeof g_live.pending_fg);
            live_view_count_last_failures_locked();
            live_publish_locked();
        } else if (g_live.call.lease.active && !g_live.call.lease.granted &&
                   lease_key_eq(g_live.call.lease.key, ev.key)) {
            g_live.call.lease = (live_lease_t){.key = {.id = 0}};
            if (g_live.call.pending_dial.active) {
                dial_gen = g_live.call.pending_dial.biz_gen;
                g_live.call.pending_dial = (live_pending_dial_t){.active = false};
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
            fg_view = live_snap_locked()->view.state != XIAOTAI_UI_SESSION_IDLE || view_is_standby(g_live.view.role) ||
                      g_live.view.close != VIEW_OPEN;
            fg_open = live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE ||
                      live_snap_locked()->room.state != XIAOTAI_UI_SESSION_IDLE;
            fg_tearing = g_live.view.close != VIEW_OPEN ||
                         g_live.view.io != VIEW_IO_IDLE ||
                         (g_live.fg_lease_draining_rtc_gen != 0U &&
                          g_live.draining_rtc_gen == g_live.fg_lease_draining_rtc_gen) ||
                         g_sess.view_starting != 0U;
        } else if (g_live.view.media_lease.active && lease_key_eq(g_live.view.media_lease.key, ev.key)) {
            g_live.view.media_lease.reclaimed = true;
            g_live.view.media_lease.returning = true;
            fg_hit = true;
            fg_view = true;
            fg_tearing = g_live.view.close != VIEW_OPEN ||
                         g_live.view.io != VIEW_IO_IDLE ||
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
        retry_answer = !g_live.ai.io_stopping && g_live.call.lease_retry;
        check_sys = !g_live.ai.io_stopping && g_live.sys_pending != SYS_IDLE;
        live_lock_release();
        if (retry_answer) live_sess_retry_answer_lease_owner();
        if (check_sys) live_sess_try_complete_pending_system_action_owner();
        if (!retry_answer && !check_sys) live_sess_schedule_passive_view_reconcile();
        break;
    }
    }

    live_sess_leave_operation();
}
