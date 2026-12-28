// SPDX-License-Identifier: MIT
/* Bounded retries for owner queue capacity and the cloud business slot. */
#include "live_session_internal.h"

static bool post_current(live_post_keep_fn keep_locked, const live_ai_io_op_t *op)
{
    if (!keep_locked) return true;
    live_lock_acquire();
    const bool keep = keep_locked(op);
    live_lock_release();
    return keep;
}

/* Only background workers and shutdown may wait for queue capacity. */
xiaotai_err_t live_sess_post_until(void (*fn)(void *), void *ctx, int64_t deadline_us,
                                     live_post_keep_fn keep_locked, const live_ai_io_op_t *op)
{
    uint32_t backoff = 10U;
    if (deadline_us <= 0) deadline_us = xiaotai_time_us() + 500000LL;
    for (;;) {
        if (!post_current(keep_locked, op)) return XIAOTAI_ERR_INVALID_STATE;
        const xiaotai_err_t err = xiaotai_run(fn, ctx);
        if (err != XIAOTAI_ERR_NO_MEM || xiaotai_on_owner()) return err;
        if (!post_current(keep_locked, op)) return XIAOTAI_ERR_INVALID_STATE;
        if (!live_sess_wait_progress(deadline_us, backoff)) return XIAOTAI_ERR_TIMEOUT;
        if (backoff < 80U) backoff *= 2U;
    }
}

bool live_sess_has_busy_step_locked(void)
{
    const live_busy_wait_t *steps = g_live.busy;
    for (unsigned i = 0U; i < LIVE_BUSY_STEPS; ++i) {
        if (steps[i].pending) return true;
    }
    return false;
}

/* Wait only while the same online period lasts, and only up to one limit per
 * generation. Reset, system actions and going offline end the wait at once. */
bool live_sess_busy_wait_locked(live_busy_wait_t *wait, uint64_t gen)
{
    if (g_live.ai.io_stopping || live_sess_system_busy_locked() || !g_live.cloud_online) return false;
    const int64_t now = xiaotai_time_us();
    if (wait->gen != gen) {
        const uint32_t ms = g_live.busy_wait_ms ? g_live.busy_wait_ms : LIVE_BUSY_WAIT_MS;
        *wait = (live_busy_wait_t){
            .gen = gen, .online_gen = g_live.online_gen, .deadline_us = now + (int64_t)ms * 1000};
    }
    return wait->online_gen == g_live.online_gen && now < wait->deadline_us;
}

/* Worker side: true means send the same request again. `current` tells whether
 * the session that queued the request still wants it. */
bool live_sess_busy_again(live_busy_wait_t *wait, xiaotai_err_t err, const live_ai_io_op_t *op,
                          bool (*current)(const live_ai_io_op_t *op))
{
    if (err != XIAOTAI_ERR_BUSY) return false;
    live_lock_acquire();
    /* Dial requests have a business generation but no RTC yet. Zero denotes an unused wait. */
    const uint64_t gen = op->rtc_gen ? op->rtc_gen : op->biz_gen;
    const bool again = live_sess_busy_wait_locked(wait, gen);
    live_lock_release();
    if (!again || !current(op)) return false;
    if (!live_sess_wait_progress(wait->deadline_us, LIVE_BUSY_POLL_MS)) return false;
    live_lock_acquire();
    const bool valid = live_sess_busy_wait_locked(wait, gen);
    live_lock_release();
    return valid && current(op);
}

/* Recheck before the next operation, not just when it returns BUSY. A
 * reconnect in between must not deliver the old request to the new session. */
bool live_sess_busy_can_run(live_busy_step_t step, uint64_t rtc_gen)
{
    live_lock_acquire();
    live_busy_wait_t *wait = &g_live.busy[step];
    const bool valid = wait->gen != rtc_gen || live_sess_busy_wait_locked(wait, rtc_gen);
    live_lock_release();
    return valid;
}

/* Owner side: true means the step runs again from the drain retry timer, so the
 * caller leaves the session as it is. Any other result ends the wait. */
bool live_sess_busy_later_owner(live_busy_step_t step, uint64_t rtc_gen, xiaotai_err_t err)
{
    live_lock_acquire();
    live_busy_wait_t *wait = &g_live.busy[step];
    const bool later = err == XIAOTAI_ERR_BUSY && live_sess_busy_wait_locked(wait, rtc_gen);
    if (later) wait->pending = true;
    else *wait = (live_busy_wait_t){0};
    live_lock_release();
    if (later) live_sess_arm_drain_retry_owner();
    return later;
}

void live_sess_run_busy_steps_owner(void)
{
    for (unsigned i = 0U; i < LIVE_BUSY_STEPS; ++i) {
        live_lock_acquire();
        const uint64_t rtc_gen = g_live.busy[i].pending ? g_live.busy[i].gen : 0U;
        g_live.busy[i].pending = false;
        const bool call = rtc_gen != 0U && rtc_gen == g_live.call.rtc_gen;
        const bool fg = rtc_gen != 0U && rtc_gen == g_live.fg_rtc_gen;
        const bool ai = fg && live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_IDLE;
        live_lock_release();
        if (!call && !fg) continue; /* The session ended while it waited. */
        if (i == LIVE_BUSY_CONNECT) {
            const xiaotai_cloud_service_rtc_event ready = {
                .generation = rtc_gen, .state = XIAOTAI_CLOUD_SERVICE_RTC_READY};
            live_session_on_rtc_event(&ready);
        } else if (i == LIVE_BUSY_START) {
            live_sess_start_target_rtc_owner(rtc_gen);
        } else if (i == LIVE_BUSY_MEMBERS) {
#if XIAOTAI_FEATURE_ROOM
            live_sess_room_refresh_members_owner(rtc_gen);
#endif
        } else if (call) {
#if CORE_ANY_CALL
            live_sess_call_start_pump_owner(rtc_gen);
#endif
        } else if (ai) {
#if XIAOTAI_FEATURE_AI_TALK
            live_sess_ai_start_pump_owner(rtc_gen);
#endif
        }
    }
}
