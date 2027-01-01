// SPDX-License-Identifier: MIT
/* What is left to do once a call is over on this device: the platform still has
 * to hear about it, and an action that starts the next session may have to wait
 * until it has. */
#include "live_session_internal.h"

#include <string.h>

#include "xiaotai/port/log.h"

#define HELD_START_US 5000000LL

/* ------------------------------------------- telling the platform */

static live_call_notice_t *next_notice_locked(unsigned lane)
{
    for (size_t i = 0U; i < g_live.call.notice_count; ++i) {
        if (g_live_variant.notices[i].lane == lane) return &g_live_variant.notices[i];
    }
    return NULL;
}

/* Cancel and hangup invalidate access and serialize with call_info in the
 * business slot. A decline before access lookup uses the separate reject slot
 * but still occupies the END lane when ending the primary call. */
bool live_sess_call_end_pending_locked(void)
{
    return next_notice_locked(LIVE_NOTICE_END) != NULL;
}

bool live_sess_call_notice_thread_locked(void)
{
    return g_live.call.notice_running[LIVE_NOTICE_END] || g_live.call.notice_running[LIVE_NOTICE_REJECT];
}

static void remove_notice_locked(live_call_notice_t *notice)
{
    const size_t left = g_live.call.notice_count - 1U - (size_t)(notice - g_live_variant.notices);
    memmove(notice, notice + 1, left * sizeof *notice);
    xiaotai_live_wipe(&g_live_variant.notices[--g_live.call.notice_count], sizeof *notice);
}

/* Losing presence keeps the account. Rebinding, revocation or replacing the
 * service invalidates the borrowed handle, including between BUSY retries. */
static bool notice_current_locked(const live_call_notice_t *notice)
{
    return notice->account_epoch && notice->account_epoch == g_live_variant.account_epoch &&
           g_live_variant.account != ACCOUNT_REVOKED && notice->cs && notice->cs == g_live.cloud_session;
}

static void deliver_notice(const live_call_notice_t *notice)
{
    unsigned attempts = 0, failures = 0;
    xiaotai_err_t err = XIAOTAI_ERR_TIMEOUT;
    while (!live_sess_deadline_expired(notice->deadline_us)) {
        live_lock_acquire();
        const bool current = notice_current_locked(notice);
        const int64_t stop = g_live_variant.notice_stop_us;
        live_lock_release();
        if (live_sess_deadline_expired(stop)) break;
        if (!current) {
            err = XIAOTAI_ERR_INVALID_STATE;
            break;
        }
        ++attempts;
        err = notice->tell(notice->cs, notice->room);
        if (!err) return;
        /* BUSY means no admission. Only transient transport/allocation
         * errors warrant another submission, within the original budget. */
        uint32_t delay = 20U;
        if (err != XIAOTAI_ERR_BUSY) {
            if ((err != XIAOTAI_ERR_TIMEOUT && err != XIAOTAI_ERR_NO_MEM) || ++failures >= 3U) break;
            delay = 100U * failures;
        }
        const int64_t deadline = stop && stop < notice->deadline_us ? stop : notice->deadline_us;
        if (!live_sess_wait_progress(deadline, delay)) break;
    }
    XIAOTAI_LOGW(LIVE_TAG, "call END failed lane=%u gen=%llu attempts=%u err=%d",
                 (unsigned)notice->lane, (unsigned long long)notice->biz_gen, attempts, (int)err);
}

/* A lane has exactly one consumer. Keep its head visible until HTTP returns. */
static bool tell_next_notice(unsigned lane)
{
    live_lock_acquire();
    live_call_notice_t *const next = next_notice_locked(lane);
    if (!next) {
        /* Test for arrivals and relinquish the lane under the same lock. */
        if (lane == LIVE_NOTICE_REJECT && live_sess_has_voip_rejection_locked()) {
            live_lock_release();
            return true;
        }
        const bool wake_system = lane == LIVE_NOTICE_REJECT && g_live.sys_pending != SYS_IDLE;
        g_live.call.notice_running[lane] = false;
        live_lock_release();
        live_sess_notify_progress();
        if (wake_system) live_sess_post_wire_drain_if_needed();
        return false;
    }
    const live_call_notice_t notice = *next;
    live_lock_release();

    deliver_notice(&notice);

    live_lock_acquire();
    live_call_notice_t *const told = next_notice_locked(lane);
    if (told && told->account_epoch == notice.account_epoch && told->biz_gen == notice.biz_gen &&
        !strcmp(told->room, notice.room)) remove_notice_locked(told);
    live_lock_release();
    live_sess_notify_progress();
    live_sess_post_wire_drain_if_needed();
    return true;
}

static void live_sess_send_voip_rejections_worker(uint32_t *backoff_ms)
{
    bool busy = false;
    for (unsigned i = 0; i < LIVE_REJECT_CAP; ++i)
        if (live_sess_retry_rejection_worker(i)) busy = true;
    /* Only an unadmitted invitation can return BUSY. Keep the original
     * deadline, but don't resubmit at the media polling cadence. */
    if (busy) {
        xiaotai_delay_ms(*backoff_ms);
        if (*backoff_ms < 400U) *backoff_ms *= 2U;
    } else {
        *backoff_ms = 100U;
    }
}

static void call_notice_thread(void *arg)
{
    const unsigned lane = (unsigned)(uintptr_t)arg;
    uint32_t backoff_ms = 100U;
    do {
        if (lane == LIVE_NOTICE_REJECT) live_sess_send_voip_rejections_worker(&backoff_ms);
    } while (tell_next_notice(lane));
    xiaotai_task_exit();
}

/* A slow platform may not hold up a running session, so a notice gets a thread
 * that lives only as long as there is something to tell. Retry low memory on
 * the drain timer; never run slow HTTP on the owner or the realtime worker. */
static void start_telling(unsigned lane)
{
    live_lock_acquire();
    /* Reset may itself decline a ringing invitation after sealing ordinary
     * admission. Its drain still joins this worker before releasing the session. */
    const bool invitation = lane == LIVE_NOTICE_REJECT && live_sess_has_voip_rejection_locked();
    const bool start = !g_live.call.notice_running[lane] && (invitation || next_notice_locked(lane));
    if (start) g_live.call.notice_running[lane] = true;
    live_lock_release();
    if (!start) return;

    xiaotai_task_t task;
    const xiaotai_task_config_t cfg = {
        .name = "live_notice",
        .entry = call_notice_thread,
        .arg = (void *)(uintptr_t)lane,
        .stack_bytes = xiaotai_mem_has_external() ? LIVE_AI_IO_STACK_BYTES_EXTERNAL : LIVE_AI_IO_STACK_BYTES,
        .stack = XIAOTAI_MEM_BULK,
        .priority = LIVE_AI_IO_PRIORITY,
        .core = XIAOTAI_CORE_ANY,
    };
    if (xiaotai_task_create(&cfg, &task) == XIAOTAI_OK) return;

    live_lock_acquire();
    g_live.call.notice_running[lane] = false;
    live_call_notice_t *const next = next_notice_locked(lane);
    const bool expired = next && (live_sess_deadline_expired(next->deadline_us) ||
                                  live_sess_deadline_expired(g_live_variant.notice_stop_us));
    if (expired) remove_notice_locked(next);
    if (lane == LIVE_NOTICE_REJECT) live_sess_expire_rejections_locked();
    live_lock_release();
    if (expired) XIAOTAI_LOGW(LIVE_TAG, "call notice expired awaiting worker: lane=%u", lane);
    live_sess_request_drain_retry();
}

void live_sess_join_notice_workers(void)
{
    for (;;) {
        live_lock_acquire();
        const bool running = live_sess_call_notice_thread_locked();
        live_lock_release();
        if (!running) return;
        if (!live_sess_wait_progress(xiaotai_time_us() + 1000000LL, 50U))
            (void)xiaotai_task_wait_notify(20U); /* Signal allocation failed. */
    }
}

/* Only task creation failure needs the drain timer or reset loop to retry. */
bool live_sess_flush_voip_rejections(void)
{
    start_telling(LIVE_NOTICE_REJECT);
    live_lock_acquire();
    const bool busy = live_sess_has_voip_rejection_locked() || g_live.call.notice_running[LIVE_NOTICE_REJECT];
    live_lock_release();
    return busy;
}

void live_sess_queue_notice_locked(live_call_notice_t notice, const char *room)
{
    if (!room || !room[0] || (notice.biz_gen && g_live_variant.last_device_end == notice.biz_gen)) return;
    notice.account_epoch = g_live_variant.account_epoch;
    if (!notice.tell || !notice_current_locked(&notice) ||
        (notice.biz_gen && notice.biz_gen <= notice.account_epoch)) {
        XIAOTAI_LOGW(LIVE_TAG, "call END dropped: stale account or unavailable operation gen=%llu",
                     (unsigned long long)notice.biz_gen);
        return;
    }
    /* A worker keeps its in-flight head visible. Neither a second terminal
     * nor a repeated ring may create a parallel request for that room. */
    for (size_t i = 0; i < g_live.call.notice_count; ++i) {
        const live_call_notice_t *pending = &g_live_variant.notices[i];
        if (pending->account_epoch == notice.account_epoch && !strcmp(pending->room, room)) return;
    }
    const unsigned limit = LIVE_CALL_NOTICE_CAP - (notice.lane == LIVE_NOTICE_REJECT ? 1U : 0U);
    if (g_live.call.notice_count >= limit) {
        XIAOTAI_LOGW(LIVE_TAG, "call END queue full lane=%u gen=%llu",
                     (unsigned)notice.lane, (unsigned long long)notice.biz_gen);
        return;
    }
    notice.deadline_us = xiaotai_time_us() + CALL_NOTICE_BUSY_US;
    live_copy_utf8(notice.room, sizeof notice.room, room);
    g_live_variant.notices[g_live.call.notice_count++] = notice;
    if (notice.biz_gen) g_live_variant.last_device_end = notice.biz_gen;
}

void live_sess_add_call_notice(live_call_notice_lane_t lane, xiaotai_cloud_service_session *cs,
                               xiaotai_err_t (*tell)(xiaotai_cloud_service_session *, const char *),
                               const char *room)
{
    const xiaotai_ui_call_t *call = &live_snap_locked()->call;
    const bool primary = call->state == XIAOTAI_UI_CALL_RINGING && !live_snap_locked()->call_is_wechat &&
                         room && !strcmp(g_live.call_room, room);
    live_sess_queue_notice_locked((live_call_notice_t){
        .cs = cs, .tell = tell, .lane = lane, .biz_gen = primary ? call->generation : 0,
    }, room);
}

void live_sess_start_call_notices(void)
{
    start_telling(LIVE_NOTICE_END);
    start_telling(LIVE_NOTICE_REJECT);
}

void live_sess_warn_call_notices(const char *when)
{
    live_lock_acquire();
    const unsigned left = g_live.call.notice_count;
    live_lock_release();
    if (left) XIAOTAI_LOGW(LIVE_TAG, "%s before the platform confirmed %u ended calls", when, left);
}

void live_sess_drop_call_notices(void)
{
    live_sess_warn_call_notices("revocation");
    live_lock_acquire();
    xiaotai_live_wipe(g_live_variant.notices, sizeof g_live_variant.notices);
    g_live.call.notice_count = 0U;
    live_lock_release();
}

/* ------------------------------------------- a start that has to wait */

static bool is_wechat_dial(uint8_t action)
{
    return action == XIAOTAI_UI_WECHAT_AUDIO_DIAL || action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
}

static bool is_dial(uint8_t action)
{
    return action == XIAOTAI_UI_DIAL || action == XIAOTAI_UI_VIDEO_DIAL ||
           action == XIAOTAI_UI_DEVICE_VIDEO_SENDONLY || action == XIAOTAI_UI_DEVICE_VIDEO_SENDRECV ||
           is_wechat_dial(action);
}

static bool is_start(uint8_t action)
{
    return is_dial(action) || action == XIAOTAI_UI_AI_START || action == XIAOTAI_UI_VIEW_OPEN ||
           action == XIAOTAI_UI_ROOM_JOIN || action == XIAOTAI_UI_ROOM_JOIN_INVITE ||
           action == XIAOTAI_UI_ROOM_JOIN_ASSIGNED || action == XIAOTAI_UI_ROOM_CREATE_OPEN ||
           action == XIAOTAI_UI_ROOM_CREATE_PROTECTED;
}

/* The last call holds the link until its RTC is out, which can be after the
 * platform has heard. AI shows that it connects and asks the platform from the
 * worker, so it only has to wait here for the link. */
static bool start_blocked_locked(uint8_t action)
{
    if (g_live.call.lease.active && g_live.call.lease_draining_rtc_gen != 0U) return true;
    return action != XIAOTAI_UI_AI_START && live_sess_call_end_pending_locked();
}

/* Keep an action that starts a session here instead of blocking the owner. The
 * screen cannot show that it waits, so it must not fire once the user has moved
 * on: every later action drops it, and so does replay_held_start_owner(). */
bool live_sess_hold_start_owner(const xiaotai_ui_request_t *req, bool external)
{
    const uint8_t action = req->action;
    if (action == XIAOTAI_UI_SET_OUTPUT || action == XIAOTAI_UI_SETTING_SET ||
        action == XIAOTAI_UI_CONTACTS_REFRESH) {
        return false; /* not a change of mind */
    }
    /* While the last WeChat attempt cannot be cancelled, redialling fails on screen at once. */
    live_lock_acquire();
    const bool told_busy = is_wechat_dial(action) && g_sess.cancel_pending.attempt != 0U;
    xiaotai_live_wipe(&g_live.held_start, sizeof g_live.held_start);
    /* Without a WeChat contact the dial only shows how to add one. */
    const bool guide = is_wechat_dial(action) && !g_live.has_wechat && live_snap_locked()->wechat_count == 0U &&
                       g_live.wechat_entry_count == 0U;
    const bool hold = is_start(action) && !guide && !told_busy && !g_live.ai.io_stopping &&
                      !live_sess_system_busy_locked() && start_blocked_locked(action);
    if (hold) {
        g_live.held_start = (live_held_start_t){
            .item = {.req = *req, .external = external},
            .call_gen = live_snap_locked()->call.generation,
            .deadline_us = xiaotai_time_us() + HELD_START_US,
            .call_state = live_snap_locked()->call.state,
            .active = true,
        };
    }
    const bool preempt = g_live.guide_request && !guide && is_start(action);
    live_lock_release();
    if (preempt) live_guide_cancel_owner();
    if (hold) live_sess_arm_drain_retry_owner();
    return hold;
}

static void replay_held_start_owner(void)
{
    uint64_t failed = 0U;
    live_lock_acquire();
    live_held_start_t held = g_live.held_start;
    if (!held.active) {
        live_lock_release();
        return;
    }
    const uint8_t action = held.item.req.action;
    /* A call or a reset came in between. */
    const bool stale = g_live.ai.io_stopping || live_sess_system_busy_locked() ||
                       held.call_gen != live_snap_locked()->call.generation || held.call_state != live_snap_locked()->call.state;
    const bool late = !stale && live_sess_deadline_expired(held.deadline_us); /* offline ends the wait too */
    /* A view does not open inside another operation. */
    const bool wait = !stale && !late && (start_blocked_locked(action) ||
                                          (action == XIAOTAI_UI_VIEW_OPEN && g_sess.view_depth != 0U));
    if (!wait) {
        xiaotai_live_wipe(&g_live.held_start, sizeof g_live.held_start);
        live_sess_cancel_rtc_drain_timer_if_idle_locked();
    }
    if (late && is_dial(action) && held.call_state == XIAOTAI_UI_CALL_IDLE) {
        failed = live_alloc_gen_locked();
    } else if (late) {
        if (action == XIAOTAI_UI_AI_START)
            live_view_ai_start_error_locked(live_sess_ai_offline_locked() ? XIAOTAI_UI_AI_START_ERROR_OFFLINE
                                                                        : XIAOTAI_UI_AI_START_ERROR_TIMEOUT);
        live_view_count_last_failures_locked();
        live_publish_locked();
    }
    live_lock_release();
    if (wait) live_sess_arm_drain_retry_owner();
    else if (failed) live_sess_publish_dial_failure(failed);
    else if (!stale && !late) live_session_dispatch_request(&held.item.req, held.item.external);
    xiaotai_live_wipe(&held, sizeof held);
}

/* ------------------------------------------- hooks of the coordinator */

/* Work for live_sess_run_waiting_owner() that only the drain timer brings back. */
bool live_sess_has_waiting_locked(void)
{
    if (g_live.held_start.active) return true;
    for (size_t i = 0U; i < g_live.call.notice_count; ++i) {
        if (!g_live.call.notice_running[g_live_variant.notices[i].lane]) return true;
    }
    return false;
}

void live_sess_run_waiting_owner(void)
{
    live_sess_start_call_notices();
    replay_held_start_owner();
}
