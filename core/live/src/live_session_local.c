// SPDX-License-Identifier: MIT
/* Optional actions of the existing desk. Only cached, revision-bound value
 * objects cross the UI boundary. All side effects run on the framework owner. */
#include "live_session_internal.h"

#if LIVE_LOCAL_WORKERS
#include "live_local_runtime.h"
#include "sound_results.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

void live_watch_resume_owner(uint64_t passive, bool incoming)
{
    live_lock_acquire();
    if (g_live_variant.local_stopping || !g_live.registered ||
        (passive && (!view_is_standby(g_live.view.role) || g_live.fg_rtc_gen != passive))) {
        live_lock_release();
        return;
    }
    if (incoming) {
        live_promote_passive_inbound_locked(passive);
        return; /* promotion releases the lock */
    }
    live_lock_release();
    live_sess_start_view_owner();
}

#if XIAOTAI_FEATURE_AI_TALK
/* One framework owner timer. Never unmute a retiring generation: teardown
 * closes transport admission, stops the pump and retires the media session. */
void live_opening_reset_locked(void)
{
    if (g_live_variant.opening.timer) xiaotai_timer_cancel(g_live_variant.opening.timer);
    g_live_variant.opening = (live_opening_t){0};
}

static bool opening_current_locked(const live_opening_t *o)
{
    return o->rtc && g_live.fg_rtc_gen == o->rtc && g_live.media_gen == o->rtc &&
           live_snap_locked()->ai.generation == o->biz && !g_live.ai.io_stopping &&
           !g_live.ai.drain_deadline && g_live.ai.transfer != AI_REPLY &&
           live_snap_locked()->ai.state != XIAOTAI_UI_SESSION_ENDING &&
           g_live_variant.account == ACCOUNT_OPEN && !g_live_variant.local_stopping;
}

static void opening_wake(void *ctx)
{
    if (!live_sess_enter_operation()) return;
    live_lock_acquire();
    live_opening_t *o = &g_live_variant.opening;
    const bool fired = o->timer && o->token == (uintptr_t)ctx;
    const bool current = fired && opening_current_locked(o);
    const uint64_t rtc = o->rtc;
    if (fired) o->timer = 0;
    live_lock_release();
    if (current) (void)live_opening_owner(rtc, OPEN_CHECK);
    live_sess_leave_operation();
}

/* An accepted packet can invalidate even a fully drained burst. Query
 * before re-sealing: an unconditional end here would hide a late packet
 * that has already played between owner ticks. No second wire END is due. */
static void opening_progress(live_opening_t *o, const xiaotai_live_media_ops_t *media, uint32_t tail_ms)
{
    bool drained = false;
    uint64_t prompt;
    if (o->phase == OPEN_TAIL) {
        xiaotai_media_status_t rc = media->progress(o->rtc, false, &drained, &prompt);
        if (!rc && drained) return;
        o->phase = OPEN_DRAIN;
        if (rc) return;
    }
    if (!media->progress(o->rtc, true, &drained, &prompt) && drained) {
        o->phase = OPEN_TAIL;
        o->tail_us = xiaotai_time_us() + 1000LL * tail_ms;
    }
}

static xiaotai_media_status_t opening_step(live_opening_t *o, const xiaotai_live_media_ops_t *media,
                                           live_open_event_t event, uint32_t limit_ms, uint32_t tail_ms,
                                           xiaotai_err_t *timer_error)
{
    if (event == OPEN_ACCEPT) {
        /* Fence before starting the pump, through the installed transport-aware control. */
        if (!media->set_inputs || !media->progress) return XIAOTAI_MEDIA_UNSUPPORTED;
        const xiaotai_media_status_t status = media->set_inputs(o->rtc, true, XIAOTAI_MEDIA_CAMERA_OFF);
        if (status) return status;
        o->limit_us = xiaotai_time_us() + 1000LL * limit_ms;
    }
    if (event == OPEN_BEGIN) o->phase = OPEN_WAIT_END;
    if (event == OPEN_END && o->phase == OPEN_WAIT_END) o->phase = OPEN_DRAIN;
    if (event != OPEN_CUT && o->phase != OPEN_WAIT_END && xiaotai_time_us() < o->limit_us)
        opening_progress(o, media, tail_ms);

    const int64_t now = xiaotai_time_us();
    if (event == OPEN_CUT || now >= o->limit_us || (o->phase == OPEN_TAIL && now >= o->tail_us)) {
        /* BUSY/IO can retain silence. Retire this session instead of
         * acknowledging a gate transition that never completed. */
        const xiaotai_media_status_t status = media->set_inputs(o->rtc, false, XIAOTAI_MEDIA_CAMERA_OFF);
        if (status) return status;
        o->phase = OPEN_RELEASED;
        return XIAOTAI_MEDIA_OK;
    }
    int64_t next = o->limit_us;
    /* Observe late admission at each 20 ms audio period and always
     * recheck the seal on the final tick, even for a shorter tail. */
    if (o->phase != OPEN_WAIT_END && next - now > 20000) next = now + 20000;
    if (o->phase == OPEN_TAIL && o->tail_us < next) next = o->tail_us;
    o->token = xiaotai_generation_next();
    *timer_error = xiaotai_timer_start((uint32_t)((next - now + 999) / 1000), opening_wake,
                                       (void *)(uintptr_t)o->token, &o->timer);
    return XIAOTAI_MEDIA_OK;
}

bool live_opening_owner(uint64_t rtc, live_open_event_t event)
{
    live_lock_acquire();
    live_opening_t o = g_live_variant.opening;
    const uint32_t limit = g_live_variant.opening_limit_ms, tail = g_live_variant.opening_tail_ms;
    /* Pump admission may retry. A second accept must never move the cap,
     * even if the first gate has already been released. */
    const bool same = o.rtc == rtc;
    if (!limit || (event == OPEN_ACCEPT ? same : !same || o.phase == OPEN_RELEASED)) {
        live_lock_release();
        return true;
    }
    if (event == OPEN_ACCEPT)
        o = (live_opening_t){.biz = live_snap_locked()->ai.generation, .rtc = rtc};
    if (!opening_current_locked(&o)) {
        live_lock_release();
        return false;
    }
    if (o.timer) xiaotai_timer_cancel(o.timer);
    g_live_variant.opening.timer = 0;
    o.timer = 0;
    const xiaotai_live_media_ops_t media = *live_media_ops();
    live_lock_release();

    xiaotai_err_t timer_error = XIAOTAI_OK;
    const xiaotai_media_status_t status = opening_step(&o, &media, event, limit, tail, &timer_error);
    const bool ok = !status && !timer_error;
    live_lock_acquire();
    const bool current = opening_current_locked(&o);
    if (current && ok) g_live_variant.opening = o;
    else if (o.timer) xiaotai_timer_cancel(o.timer);
    live_lock_release();
    /* opening_gate logs the raw media status (not a port error). Its UI
     * reason comes from the media domain. opening_timer uses xiaotai_err_t. */
    if (current && status)
        live_sess_fail_ai_session_owner(o.biz, rtc, "opening_gate", (int)status, true, live_sess_ai_media_error(status));
    else if (current && timer_error)
        live_sess_fail_ai_session_owner(o.biz, rtc, "opening_timer", timer_error, true, XIAOTAI_UI_AI_START_ERROR_OTHER);
    return current && ok;
}
#endif

void live_local_finish_ai_owner(void)
{
    live_lock_acquire();
    const int64_t deadline = g_live.ai.drain_deadline;
    const uint64_t rtc = g_live.fg_rtc_gen;
    const bool active = deadline && rtc && live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE &&
                        g_live.ai.transfer != AI_REPLY && !g_live.ai.io_stopping;
    live_lock_release();
    if (!active || !live_sess_enter_operation()) return;
    const xiaotai_live_media_ops_t *media = live_media_ops();
    bool drained = false;
    uint64_t completed = 0;
    xiaotai_media_status_t rc = media->progress ? media->progress(rtc, true, &drained, &completed)
                                               : XIAOTAI_MEDIA_UNSUPPORTED;
    if (drained || (rc != XIAOTAI_MEDIA_OK && rc != XIAOTAI_MEDIA_BUSY) || xiaotai_time_us() >= deadline) {
        live_lock_acquire();
        bool same = g_live.fg_rtc_gen == rtc && g_live.ai.drain_deadline == deadline &&
                    live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai.transfer != AI_REPLY;
        live_lock_release();
        if (same) (void)live_sess_teardown_fg_activity_owner();
    }
    live_sess_leave_operation();
}

bool live_local_drain_ai_owner(uint64_t rtc)
{
    live_lock_acquire();
    bool can_drain = g_live.fg_rtc_gen == rtc &&
        live_snap_locked()->ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai.transfer != AI_REPLY;
    if (can_drain && !g_live.ai.drain_deadline) {
        live_opening_reset_locked();
        g_live.ai.drain_deadline = xiaotai_time_us() + 15000000;
        live_publish_locked();
    }
    live_lock_release();
    if (can_drain) live_local_finish_ai_owner();
    return can_drain;
}

static bool digits_hex(const char *text)
{
    for (; *text; ++text)
        if (!(*text >= 'A' && *text <= 'F') && !(*text >= 'a' && *text <= 'f') && !(*text >= '0' && *text <= '9'))
            return false;
    return true;
}

static bool zero_tail(const char *text, size_t capacity)
{
    const char *end = memchr(text, 0, capacity);
    if (!end) return false;
    for (++end; end < text + capacity; ++end)
        if (*end) return false;
    return true;
}

bool live_local_profile_valid(const xiaotai_ui_request_t *q, const xiaotai_ui_wifi_profile_t *p)
{
    if (!p || p->security > XIAOTAI_UI_WIFI_OTHER || p->hidden > 1 || p->confirm_current > 1 || !p->ssid[0] ||
        !zero_tail(p->ssid, sizeof p->ssid) || !zero_tail(p->password, sizeof p->password) ||
        (!q->generation && !p->hidden))
        return false;
    for (const unsigned char *c = (const unsigned char *)p->ssid; *c; ++c)
        if (*c < 32 || *c == 127) return false;
    if (q->value != XIAOTAI_UI_WIFI_FORGET && p->confirm_current) return false;
    if (q->value != XIAOTAI_UI_WIFI_JOIN) return !p->hidden && !p->password[0];
    if (p->security == XIAOTAI_UI_WIFI_OPEN) return !p->password[0];
    size_t length = strlen(p->password);
    if (length == 64) return p->security <= XIAOTAI_UI_WIFI_WPA_WPA2 && digits_hex(p->password);
    if (length < 8 || length > 63) return false;
    for (const unsigned char *c = (const unsigned char *)p->password; *c; ++c)
        if (*c < 32 || *c == 127) return false;
    return true;
}

xiaotai_err_t live_local_validate(const xiaotai_ui_request_t *q)
{
    bool valid = false;
    switch (q->action) {
    case XIAOTAI_UI_ALERT_ARM:
        valid = q->generation != 0;
        break;
    case XIAOTAI_UI_WIFI_PROFILE:
        valid = q->value >= XIAOTAI_UI_WIFI_JOIN && q->value <= XIAOTAI_UI_WIFI_FORGET;
        break;
    case XIAOTAI_UI_OBSERVE:
        valid = !q->generation && q->value <= 1;
        break;
    case XIAOTAI_UI_SOUND_CONTROL:
        switch (q->muted) {
        case XIAOTAI_UI_SOUND_REPLAY:
            valid = q->generation != 0;
            break;
        case XIAOTAI_UI_SOUND_ENABLE:
        case XIAOTAI_UI_SOUND_SPEECH:
            valid = !q->generation && q->value <= 1;
            break;
        case XIAOTAI_UI_SOUND_COOLDOWN:
            valid = !q->generation;
            break;
        case XIAOTAI_UI_SOUND_STOP:
        case XIAOTAI_UI_SOUND_REFRESH:
            valid = !q->generation && !q->value;
            break;
        default:
            break;
        }
        break;
    case XIAOTAI_UI_NETWORK_RETRY:
    case XIAOTAI_UI_WIFI_SCAN:
    case XIAOTAI_UI_ALERT_DISARM:
        valid = !q->generation && !q->value;
        break;
    default:
        break;
    }
    return valid ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

uint64_t live_local_actions_locked(bool foreground)
{
    uint64_t mask = g_live_variant.account == ACCOUNT_REVOKED ? 0 : live_observation_actions_locked(foreground);
    if (!foreground) {
        mask |= UINT64_C(1) << XIAOTAI_UI_NETWORK_RETRY;
        if (live_view_locked()->station.list_revision)
            mask |= (UINT64_C(1) << XIAOTAI_UI_WIFI_SCAN) | (UINT64_C(1) << XIAOTAI_UI_WIFI_PROFILE);
    }
    return mask;
}

xiaotai_err_t live_local_target_locked(const xiaotai_ui_request_t *q, const xiaotai_ui_wifi_profile_t *p)
{
    if (q->action == XIAOTAI_UI_NETWORK_RETRY || q->action == XIAOTAI_UI_WIFI_SCAN) return XIAOTAI_OK;
    if (q->action != XIAOTAI_UI_WIFI_PROFILE) return live_observation_target_locked(q);
    if (!p || (q->generation && q->generation != live_view_locked()->station.list_revision)) return XIAOTAI_ERR_INVALID_STATE;
    if (q->value == XIAOTAI_UI_WIFI_FORGET && !p->confirm_current &&
        p->security == live_view_locked()->station.current_security && !strcmp(p->ssid, live_view_locked()->network_view.ssid))
        return XIAOTAI_ERR_NOT_ALLOWED;
    if (live_view_locked()->station.connecting && (!live_view_locked()->station.automatic || q->value == XIAOTAI_UI_WIFI_FORGET))
        return XIAOTAI_ERR_BUSY;
    return XIAOTAI_OK;
}

void live_local_station_changed(void)
{
    live_lock_acquire();
    live_view_station_dirty_locked();
    live_lock_release();
    live_local_tick();
}

static void refresh_station_owner(void)
{
    live_lock_acquire();
    bool needed = live_view_locked()->station_dirty || !live_view_locked()->station.list_revision ||
                  live_view_locked()->network_view.cloud_connected != live_snap_locked()->online;
    xiaotai_live_system_hooks_t hooks = g_live_variant.system_hooks;
    live_lock_release();
    if (!needed || !hooks.station_read) return;
    live_station_t p;
    if (hooks.station_read(&p)) return;
    live_lock_acquire();
    if (g_live.registered && !g_live_variant.local_stopping) {
        live_view_station_locked(&p);
    }
    live_lock_release();
}

void live_local_dispatch_owner(const xiaotai_ui_request_t *q, const xiaotai_ui_wifi_profile_t *p)
{
    xiaotai_err_t result;
    switch (q->action) {
    case XIAOTAI_UI_NETWORK_RETRY:
    case XIAOTAI_UI_WIFI_SCAN:
    case XIAOTAI_UI_WIFI_PROFILE:
        live_lock_acquire();
        xiaotai_live_system_hooks_t hooks = g_live_variant.system_hooks;
        live_lock_release();
        result = hooks.station_submit ? hooks.station_submit(q, p) : XIAOTAI_ERR_NOT_SUPPORTED;
        break;
    default:
        live_observation_dispatch_owner(q);
        return;
    }
    live_lock_acquire();
    live_view_station_result_locked(result);
    live_lock_release();
}

xiaotai_err_t xiaotai_ui_wifi_view(uint64_t revision, xiaotai_ui_wifi_view_t *out)
{
    if (!revision || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t err = XIAOTAI_OK;
    if (!g_live.registered || live_snap_locked()->network_revision != revision)
        err = XIAOTAI_ERR_INVALID_STATE;
    else if (!live_view_locked()->station.list_revision)
        err = XIAOTAI_ERR_NOT_SUPPORTED;
    else
        *out = live_view_locked()->station;
    live_lock_release();
    return err;
}

xiaotai_err_t xiaotai_ui_wifi_row(uint64_t revision, uint16_t index, xiaotai_ui_wifi_row_t *out)
{
    if (!revision || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    const bool valid = g_live.registered && live_view_locked()->station.list_revision == revision && !g_live_variant.local_stopping;
    xiaotai_live_system_hooks_t hooks = g_live_variant.system_hooks;
    live_lock_release();
    if (!valid) return XIAOTAI_ERR_INVALID_STATE;
    return hooks.station_row ? hooks.station_row(revision, index, out) : XIAOTAI_ERR_NOT_SUPPORTED;
}

/* Coalesce ticks when the owner is busy. The display and the network worker
 * must not run session or recognition work on their own threads. */
static void tick_owner(void *unused)
{
    (void)unused;
    live_lock_acquire();
    g_live_variant.local_tick_pending = false;
    bool active = g_live.registered && !g_live_variant.local_stopping;
    live_lock_release();
    if (!active) return;
    live_sess_inputs_done_owner(NULL);
    refresh_station_owner();
    live_local_finish_ai_owner();
    live_observation_tick_owner();
}

static bool portrait_layout;
void live_local_layout(bool portrait)
{
    portrait_layout = portrait;
}
bool live_local_portrait(void)
{
    return portrait_layout;
}

void live_local_tick(void)
{
    if (!live_lock_try_acquire()) return;
    if (g_live.registered && !g_live_variant.local_stopping && !g_live_variant.local_tick_pending)
        g_live_variant.local_tick_pending = xiaotai_run(tick_owner, NULL) == XIAOTAI_OK;
    live_lock_release();
}

/* A delayed owner job must never retain the shutdown caller's stack. */
static atomic_uint reset_ack;

static void reset_owner(void *ticket)
{
    live_observation_reset_owner();
    atomic_store(&reset_ack, (unsigned)(uintptr_t)ticket);
    live_sess_notify_progress();
}

void live_local_shutdown(void)
{
    live_lock_acquire();
    bool started = g_live.registered && !g_live_variant.local_stopping && live_view_locked()->local_revisions.sound;
    g_live_variant.local_stopping = true;
    xiaotai_live_wipe(&g_live_variant.station_profile, sizeof g_live_variant.station_profile);
    g_live_variant.profile_pending = false;
    live_publish_locked();
    live_lock_release();
    /* Called only by the main task, including a failed foreground start.
     * Stop admission first. Retire the owner's readers before taking the
     * last reply here. A failed framework start has no running owner. */
    live_local_sound_pause();
    if (started) {
        const unsigned ticket = xiaotai_generation_next();
        /* An accepted tail job can be discarded by framework reset. Only
         * take over once the owner has actually exited. A slow owner may
         * still be reading the reply, so a timeout alone is not a handoff. */
        bool queued = false;
        while (!xiaotai_on_owner() && xiaotai_framework_active() && atomic_load(&reset_ack) != ticket) {
            const int64_t deadline = xiaotai_time_us() + 2000000LL;
            if (!queued)
                queued = live_sess_post_until(reset_owner, (void *)(uintptr_t)ticket, deadline,
                                              NULL, NULL) == XIAOTAI_OK;
            if (xiaotai_framework_active() && atomic_load(&reset_ack) != ticket)
                (void)live_sess_wait_progress(xiaotai_time_us() + 100000LL, 100U);
        }
        if (atomic_load(&reset_ack) != ticket) reset_owner((void *)(uintptr_t)ticket);
    }
    sound_worker_shutdown();
}
#endif
