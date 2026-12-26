// SPDX-License-Identifier: MIT
/* Optional actions of the existing desk. Only cached, revision-bound value
 * objects cross the UI boundary. All side effects run on the framework owner. */
#include "live_session_internal.h"

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "local.h"
#include "sound_results.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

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
    case XIAOTAI_UI_AI_INTERRUPT:
        valid = q->generation && !q->value;
        break;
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
    uint64_t mask = live_observation_actions_locked(foreground);
    if (!foreground) {
        mask |= UINT64_C(1) << XIAOTAI_UI_NETWORK_RETRY;
        if (g_live.station.list_revision)
            mask |= (UINT64_C(1) << XIAOTAI_UI_WIFI_SCAN) | (UINT64_C(1) << XIAOTAI_UI_WIFI_PROFILE);
    }
    if (g_live.snap.ai.state == XIAOTAI_UI_SESSION_ACTIVE && g_live.ai_handshake_acked &&
        g_live.ai_interrupt_size && (!g_live.ai_await_begin || g_live.ai_drain_deadline) &&
        !g_live.ai_handoff_pending && !g_live.ai_io_stopping && g_live.fg_rtc_gen)
        mask |= UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT;
    return mask;
}

xiaotai_err_t live_local_target_locked(const xiaotai_ui_request_t *q, const xiaotai_ui_wifi_profile_t *p)
{
    if (q->action == XIAOTAI_UI_AI_INTERRUPT)
        return q->generation == g_live.snap.ai.generation ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
    if (q->action == XIAOTAI_UI_NETWORK_RETRY || q->action == XIAOTAI_UI_WIFI_SCAN) return XIAOTAI_OK;
    if (q->action != XIAOTAI_UI_WIFI_PROFILE) return live_observation_target_locked(q);
    if (!p || (q->generation && q->generation != g_live.station.list_revision)) return XIAOTAI_ERR_INVALID_STATE;
    if (q->value == XIAOTAI_UI_WIFI_FORGET && !p->confirm_current &&
        p->security == g_live.station.current_security && !strcmp(p->ssid, g_live.network_view.ssid))
        return XIAOTAI_ERR_NOT_ALLOWED;
    if (g_live.station.connecting && (!g_live.station.automatic || q->value == XIAOTAI_UI_WIFI_FORGET))
        return XIAOTAI_ERR_BUSY;
    return XIAOTAI_OK;
}

static void advance_station_locked(void)
{
    if (!++g_live.snap.network_revision) ++g_live.snap.network_revision;
    live_publish_locked();
}

void live_local_station_changed(void)
{
    live_lock_acquire();
    g_live.station_dirty = true;
    live_lock_release();
    live_local_tick();
}

static void refresh_station_owner(void)
{
    live_lock_acquire();
    bool needed = g_live.station_dirty || !g_live.station.list_revision ||
                  g_live.network_view.cloud_connected != g_live.snap.online;
    xiaotai_live_system_hooks_t hooks = g_live.system_hooks;
    live_lock_release();
    if (!needed || !hooks.station_read) return;
    live_station_t p;
    if (hooks.station_read(&p)) return;
    live_lock_acquire();
    if (g_live.registered && !g_live.local_stopping) {
        g_live.station_dirty = false;
        if (g_live.station.list_revision == p.wifi.list_revision)
            p.wifi.submission_error = g_live.station.submission_error;
        g_live.station = p.wifi;
        p.link.cloud_connected = g_live.snap.online;
        p.link.time_synced = g_live.network_view.time_synced;
        memcpy(p.link.service_host, g_live.network_view.service_host, sizeof p.link.service_host);
        g_live.network_view = p.link;
        g_live.snap.wifi_signal_bars = p.link.signal_bars;
        advance_station_locked();
    }
    live_lock_release();
}

void live_local_dispatch_owner(const xiaotai_ui_request_t *q, const xiaotai_ui_wifi_profile_t *p)
{
    xiaotai_err_t result;
    switch (q->action) {
    case XIAOTAI_UI_AI_INTERRUPT:
        live_local_interrupt_owner(q->generation);
        return;
    case XIAOTAI_UI_NETWORK_RETRY:
    case XIAOTAI_UI_WIFI_SCAN:
    case XIAOTAI_UI_WIFI_PROFILE:
        live_lock_acquire();
        xiaotai_live_system_hooks_t hooks = g_live.system_hooks;
        live_lock_release();
        result = hooks.station_submit ? hooks.station_submit(q, p) : XIAOTAI_ERR_NOT_SUPPORTED;
        break;
    default:
        live_observation_dispatch_owner(q);
        return;
    }
    live_lock_acquire();
    g_live.station.submission_error = result;
    advance_station_locked();
    live_lock_release();
}

xiaotai_err_t xiaotai_ui_wifi_view(uint64_t revision, xiaotai_ui_wifi_view_t *out)
{
    if (!revision || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    xiaotai_err_t err = XIAOTAI_OK;
    if (!g_live.registered || g_live.snap.network_revision != revision)
        err = XIAOTAI_ERR_INVALID_STATE;
    else if (!g_live.station.list_revision)
        err = XIAOTAI_ERR_NOT_SUPPORTED;
    else
        *out = g_live.station;
    live_lock_release();
    return err;
}

xiaotai_err_t xiaotai_ui_wifi_row(uint64_t revision, uint16_t index, xiaotai_ui_wifi_row_t *out)
{
    if (!revision || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    const bool valid = g_live.registered && g_live.station.list_revision == revision && !g_live.local_stopping;
    xiaotai_live_system_hooks_t hooks = g_live.system_hooks;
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
    g_live.local_tick_pending = false;
    bool active = g_live.registered && !g_live.local_stopping;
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
    if (g_live.registered && !g_live.local_stopping && !g_live.local_tick_pending)
        g_live.local_tick_pending = xiaotai_run(tick_owner, NULL) == XIAOTAI_OK;
    live_lock_release();
}

static void reset_owner(void *ack)
{
    live_observation_reset_owner();
    atomic_store((atomic_bool *)ack, true);
}

void live_local_shutdown(void)
{
    live_lock_acquire();
    bool started = g_live.registered && !g_live.local_stopping && g_live.local_revisions.sound;
    g_live.local_stopping = true;
    xiaotai_live_wipe(&g_live.station_profile, sizeof g_live.station_profile);
    g_live.profile_pending = false;
    live_publish_locked();
    live_lock_release();
    /* Called only by the main task, including a failed foreground start.
     * Stop admission first. Retire the owner's readers before taking the
     * last reply here. A failed framework start has no running owner. */
    live_local_sound_pause();
    if (started) {
        atomic_bool ack = false;
        xiaotai_err_t err;
        while ((err = xiaotai_run(reset_owner, &ack)) == XIAOTAI_ERR_NO_MEM) xiaotai_delay_ms(2);
        if (err == XIAOTAI_OK) {
            while (!atomic_load(&ack)) xiaotai_delay_ms(2);
        } else if (!xiaotai_framework_active()) {
            reset_owner(&ack);
        }
    }
    sound_worker_shutdown();
}
#endif /* XIAOTAI_LIVE_LOCAL_UI */
