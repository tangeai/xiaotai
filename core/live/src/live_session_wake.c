// SPDX-License-Identifier: MIT
/* Score-only observation for the device pipeline. The framework owner polls
 * even in the absence of UI refreshes. Only the media worker touches PCM. */
#include "live_session_internal.h"

#ifdef XT_LIVE_WAKE
#if LIVE_LOCAL_WORKERS
#error "Device wake and local UI cannot both own observation"
#endif
#include "live_watch.h"

typedef struct {
    uint64_t account, login;
    int64_t deadline;
} wake_request_t;

static wake_request_t request;

static bool admitted_locked(void)
{
    const xiaotai_ui_snapshot_t *s = live_snap_locked();
    const xiaotai_ui_settings_view_t *settings = &live_view_locked()->settings_view;
    return !live_observation_busy_locked() && !g_live.q_count && g_live.ai.transfer == AI_FREE &&
           g_live.business_installed && g_live.has_cloud_ops && g_live.cloud_session &&
           g_live_variant.account == ACCOUNT_OPEN && g_live_variant.account_epoch &&
           g_live.net_connected && g_live.cloud_online && g_live.online_gen &&
           g_live_variant.login == g_live.online_gen && s->online && s->binding.state == XIAOTAI_UI_BOUND &&
           !s->mic_muted && !s->muted && settings->mic_enabled && settings->voice_wake &&
           (settings->supported_mask & (1U << XIAOTAI_UI_SETTING_VOICE_WAKE)) &&
           (s->actions & (UINT64_C(1) << XIAOTAI_UI_AI_START));
}

static bool current_locked(void)
{
    return request.account == g_live_variant.account_epoch && request.login == g_live.online_gen;
}

static void observe(void *unused)
{
    (void)unused;
    if (!live_sess_enter_operation()) return;
    live_lock_acquire();
    g_live_variant.local_tick_pending = false;
    if (!g_live_variant.wake_timer) {
        live_lock_release();
        live_sess_leave_operation();
        return;
    }
    if (!admitted_locked() || (request.account && !current_locked())) {
        request = (wake_request_t){0};
        live_watch_relinquish_owner();
    } else if (!request.account && !live_watch_owned_locked()) {
        request.account = g_live_variant.account_epoch;
        request.login = g_live.online_gen;
    }
    const bool listen = request.account && !request.deadline;
    live_lock_release();

    live_watch_status_t sample = {0};
    live_watch_tick_owner(&(live_watch_config_t){.threshold = listen ? 850000U : 0}, &sample);

    /* A detection is only a ticket. Retire the input lease first and fence
     * both the sampled generation and any intervening login or revocation. */
    live_lock_acquire();
    bool start = false, retire = false;
    const int64_t now = xiaotai_time_us();
    if (!admitted_locked() || !current_locked() || sample.error) {
        request = (wake_request_t){0};
        live_watch_relinquish_owner();
    } else if (request.deadline) {
        if (!live_watch_owned_locked()) {
            start = now <= request.deadline;
            request = (wake_request_t){0};
        }
    } else if (sample.config.threshold && sample.gen && sample.local.generation == sample.gen) {
        /* Every hit retires this generation, including rejected starts. */
        if (sample.local.detections) {
            retire = true;
            request.deadline = now + LIVE_LEASE_HANDOFF_TIMEOUT_US;
            live_watch_relinquish_owner();
        }
    }
    live_lock_release();
    if (retire) live_local_tick();
    if (start) live_sess_start_ai_owner();
    live_sess_leave_operation();
}

/* Worker completions and preemption request a prompt poll. The periodic
 * owner timer also recovers from a full job queue or a contended lock. */
void live_local_tick(void)
{
    if (!live_lock_try_acquire()) return;
    if (g_live_variant.wake_timer && g_live.registered && !g_live.ai.io_stopping && !g_live_variant.local_tick_pending)
        g_live_variant.local_tick_pending = xiaotai_run(observe, NULL) == XIAOTAI_OK;
    live_lock_release();
}

static bool watch_active_locked(const live_ai_io_op_t *op)
{
    (void)op;
    return g_live.registered && !g_live.ai.io_stopping && g_live_variant.wake_timer &&
           live_watch_owned_locked();
}

/* Without a recurring timer the worker must reliably hand completion
 * back to the owner, even across a full queue or contended live lock. */
void live_wake_worker_done(void)
{
    (void)live_sess_post_until(observe, NULL, 0, watch_active_locked, NULL);
}

static void poll(void *unused)
{
    live_lock_acquire();
    bool active = g_live.registered && !g_live.ai.io_stopping && g_live_variant.wake_timer;
    if (active && xiaotai_timer_start(50, poll, NULL, &g_live_variant.wake_timer))
        g_live_variant.local_stopping = true;
    live_lock_release();
    if (active) observe(unused);
}

xiaotai_err_t live_wake_start_locked(void)
{
    request = (wake_request_t){0};
    return xiaotai_timer_start(50, poll, NULL, &g_live_variant.wake_timer);
}

void live_watch_resume_owner(uint64_t passive, bool incoming)
{
    live_lock_acquire();
    if (!g_live.registered || g_live.ai.io_stopping ||
        (passive && (!view_is_standby(g_live.view.role) || g_live.fg_rtc_gen != passive))) {
        live_lock_release();
        return;
    }
    if (incoming) {
        live_promote_passive_inbound_locked(passive);
        return;
    }
    live_lock_release();
    live_sess_start_view_owner();
}
#endif
