// SPDX-License-Identifier: MIT
/* Private to view_model.c. Uses its storage and revision lock. */
#if LIVE_LOCAL_WORKERS
#include "local.h"

#define LOCAL_SETTINGS_MASK (1U << XIAOTAI_UI_SETTING_WAKE_SENSITIVITY)

static uint64_t local_actions_locked(uint64_t mask, bool sys_busy, bool foreground)
{
    if (!sys_busy && !g_live_variant.local_stopping) mask |= live_local_actions_locked(foreground);
    const uint64_t gen = s_view.snap.call.generation;
    const bool current = gen && g_live_variant.inputs.call == gen && g_live_variant.inputs.rtc == g_live.call.rtc_gen;
    if (gen && (g_live_variant.queued_mic == gen || (current && g_live_variant.inputs.muted != !!s_view.snap.call_mic_muted)))
        mask &= ~(UINT64_C(1) << XIAOTAI_UI_CALL_MIC_TOGGLE);
    if (gen && (g_live_variant.queued_camera == gen || (current && g_live_variant.inputs.off != !!s_view.snap.call_camera_off)))
        mask &= ~(UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE);
    return mask;
}

static void set_wake_sensitivity_locked(uint16_t val)
{
    if (s_view.wake.sensitivity == val) return;
    s_view.wake.sensitivity = (uint8_t)val;
    if (!++s_view.local_revisions.wake) ++s_view.local_revisions.wake;
}

xiaotai_err_t xiaotai_ui_ringing_call(uint64_t revision, uint16_t index,
                                      xiaotai_ui_call_t *out, uint8_t *is_wechat)
{
    if (!revision || !out || !is_wechat) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_err_t err = lock_revision(revision, out);
    if (err) return err;
    if (s_view.snap.call.state != XIAOTAI_UI_CALL_RINGING || index > g_sess.waiting_count) {
        live_lock_release();
        return XIAOTAI_ERR_NOT_FOUND;
    }
    const live_waiting_call_t *other = index ? &g_sess.waiting[index - 1U] : NULL;
    const xiaotai_ui_call_t call = other ? other->call : s_view.snap.call;
    const uint8_t wechat = other ? other->wechat : live_snap_locked()->call_is_wechat;
    live_lock_release();
    *out = call;
    *is_wechat = wechat;
    return XIAOTAI_OK;
}

static void advance_station_locked(void)
{
    if (!++s_view.snap.network_revision) ++s_view.snap.network_revision;
    live_publish_locked();
}

void live_view_station_dirty_locked(void)
{
    s_view.station_dirty = true;
}

void live_view_station_locked(live_station_t *p)
{
    s_view.station_dirty = false;
    if (s_view.station.list_revision == p->wifi.list_revision)
        p->wifi.submission_error = s_view.station.submission_error;
    p->link.cloud_connected = s_view.snap.online;
    p->link.time_synced = s_view.network_view.time_synced;
    memcpy(p->link.service_host, s_view.network_view.service_host, sizeof p->link.service_host);
    if (!memcmp(&s_view.station, &p->wifi, sizeof p->wifi) &&
        !memcmp(&s_view.network_view, &p->link, sizeof p->link)) return;
    s_view.station = p->wifi;
    s_view.network_view = p->link;
    s_view.snap.wifi_signal_bars = p->link.signal_bars;
    advance_station_locked();
}

void live_view_station_result_locked(xiaotai_err_t result)
{
    s_view.station.submission_error = result;
    advance_station_locked();
}
#else
#define LOCAL_SETTINGS_MASK 0U
static inline uint64_t local_actions_locked(uint64_t mask, bool sys_busy, bool foreground)
{
    (void)sys_busy;
    (void)foreground;
    return mask;
}
static inline void set_wake_sensitivity_locked(uint16_t val) { (void)val; }
#endif
