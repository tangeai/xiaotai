// SPDX-License-Identifier: MIT
/* Owner side of the optional desk monitor. Keep trigger history private.
 * Views copy values only and never hold a contact route, a model or PCM. */
#include "live_session_internal.h"

#if LIVE_WATCH_WORKER
#include "live_watch.h"

bool live_observation_busy_locked(void)
{
    return !g_live.registered || g_live_variant.local_stopping || g_live.ai.io_stopping || live_sess_system_busy_locked() ||
           g_live.pending_fg.lease.active || g_live.call.pending_dial.active || g_live.call.lease.active ||
           g_live.view.media_lease.active || (g_live.fg_lease.active && !view_is_standby(g_live.view.role)) ||
           live_snap_locked()->call.state != XIAOTAI_UI_CALL_IDLE || live_snap_locked()->room.state || live_snap_locked()->ai.state ||
           live_snap_locked()->view.state || g_live.view.close != VIEW_OPEN || (g_live.media_gen != 0U) ||
           g_live.draining_rtc_gen || g_live.ai.transfer == AI_REPLY || g_live.held_start.active;
}
#endif

#if LIVE_LOCAL_WORKERS
#include "live_choices.h"
#include "local.h"
#include "scene_evidence.h"
#include "xiaotai/media_control.h"
#include "vision_alarm.h"
#include "xiaotai/identity.h"
#include <string.h>

enum { WAKE_OFF, WAKE_WAITING, WAKE_WARMUP, WAKE_LISTENING, WAKE_COOLDOWN, WAKE_ERROR };
static struct {
    uint32_t epoch;
    live_choices_t saved;
    int64_t write_after;
    uint64_t book, camera, wake_source, detections, alert, alert_camera, wake_deadline;
    uint16_t recipient;
    VisionEvidence scene;
    VisionAlarm alarm;
    bool enabled;
} observer;

static unsigned position(unsigned sensitivity)
{
    return sensitivity >= 75 ? 1 : sensitivity <= 25 ? 3 : 2;
}

static uint16_t threshold(unsigned sensitivity)
{
    unsigned level = position(sensitivity);
    return level == 1 ? 700 : level == 2 ? 850 : 950;
}

static void save_owner(bool now)
{
    live_lock_acquire();
    const unsigned sensitivity = live_view_locked()->wake.sensitivity;
    live_choices_t p = {.volume = live_snap_locked()->volume_percent,
                        .muted = live_snap_locked()->muted,
                        .brightness = live_view_locked()->settings_view.brightness_percent,
                        .sensitivity = sensitivity,
                        .level = live_view_locked()->settings_view.voice_wake ? position(sensitivity) : 0};
    live_sound_options_locked(&p.monitor, &p.speech, &p.cooldown);
    live_lock_release();
    const live_choices_t *v = &observer.saved;
    if (p.volume == v->volume && p.brightness == v->brightness && p.muted == v->muted && p.level == v->level &&
        p.sensitivity == v->sensitivity && p.cooldown == v->cooldown && p.monitor == v->monitor &&
        p.speech == v->speech) {
        observer.write_after = 0;
        return;
    }
    int64_t time = xiaotai_time_us();
    bool revoked = (!p.monitor && observer.saved.monitor) || (!p.speech && observer.saved.speech) ||
                   (!p.level && observer.saved.level);
    if (!observer.write_after) observer.write_after = time + 1000000;
    if (!now && !revoked && time < observer.write_after) return;
    if (live_choices_write(&p, observer.epoch))
        observer.write_after = time + 4000000;
    else {
        observer.saved = p;
        observer.write_after = 0;
    }
}

static bool authorized_locked(void)
{
    return live_snap_locked()->binding.state == XIAOTAI_UI_BOUND && observer.epoch == xiaotai_identity_generation() &&
           g_live.system_action != SYS_FACTORY_RESET && !g_live_variant.local_stopping;
}

static bool recipient_locked(uint64_t book, uint16_t n)
{
    if (!authorized_locked() || !live_snap_locked()->online || !book || book != live_snap_locked()->contacts_generation ||
        n >= live_snap_locked()->wechat_count || n >= g_live.wechat_entry_count)
        return false;
    const live_wechat_entry_t *w = &g_live.wechats[n];
    /* Match the route selected by the shared dial path. A legacy
     * contact must never stand in for a different address book row. */
    return w->has_opaque_ref || (n == 0U && w->legacy_first && g_live.has_wechat);
}

uint64_t live_observation_actions_locked(bool foreground)
{
    uint64_t mask = (UINT64_C(1) << XIAOTAI_UI_ALERT_DISARM) | (UINT64_C(1) << XIAOTAI_UI_SOUND_CONTROL);
    if (!foreground || live_view_locked()->observation.enabled) mask |= UINT64_C(1) << XIAOTAI_UI_OBSERVE;
    if (!live_action_disabled(XIAOTAI_UI_ALERT_ARM) && !foreground &&
        !live_view_locked()->observation.armed && live_snap_locked()->online && live_snap_locked()->wechat_count &&
        live_snap_locked()->contacts_generation && authorized_locked())
        mask |= UINT64_C(1) << XIAOTAI_UI_ALERT_ARM;
    return mask;
}

xiaotai_err_t live_observation_target_locked(const xiaotai_ui_request_t *q)
{
    switch (q->action) {
    case XIAOTAI_UI_ALERT_ARM:
        if (live_action_disabled(q->action)) return XIAOTAI_ERR_NOT_SUPPORTED;
        return recipient_locked(q->generation, q->value) && !live_view_locked()->observation.armed ? XIAOTAI_OK
                                                                                      : XIAOTAI_ERR_INVALID_STATE;
    case XIAOTAI_UI_OBSERVE:
        return q->value && live_observation_busy_locked() ? XIAOTAI_ERR_BUSY : XIAOTAI_OK;
    case XIAOTAI_UI_ALERT_DISARM:
        return XIAOTAI_OK;
    case XIAOTAI_UI_SOUND_CONTROL:
        if ((q->muted == XIAOTAI_UI_SOUND_ENABLE || q->muted == XIAOTAI_UI_SOUND_SPEECH) && q->value &&
            !authorized_locked())
            return XIAOTAI_ERR_NOT_ALLOWED;
        return live_sound_check_locked(q);
    default:
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
}

static void disarm(VisionAlarmStatus why)
{
    observer.book = observer.alert = observer.alert_camera = 0;
    vision_alarm_disarm(&observer.alarm);
    observer.alarm.status = why;
}

static void picture_locked(const live_watch_status_t *s)
{
    const VisionMonitorSnapshot *v = &observer.scene.view;
    const VisionAlarm *a = &observer.alarm;
    xiaotai_ui_observation_view_t next = {
        .slots = {{.event_id = VISION_ALARM_FIRE}, {.event_id = VISION_ALARM_FALL}},
        .state = !observer.enabled   ? VISION_OFF
                 : s->error          ? VISION_ERROR
                 : !s->config.camera ? VISION_PAUSED
                 : !v->frames        ? VISION_STARTING
                                     : VISION_ACTIVE,
        .enabled = observer.enabled,
        .armed = a->armed,
        .alert_state = a->status,
        .reason = a->kind,
        .error = observer.enabled ? s->error : 0};
    if (next.state == VISION_ACTIVE) {
        next.slots[0].score_milli = v->flame_evidence_percent * 10;
        next.slots[1].score_milli = v->fall_percent * 10;
        next.available = (v->flame_available ? 1 : 0) | (v->fall_available ? 2 : 0);
        next.detected = (v->flame_detected ? 1 : 0) | (v->fall_suspected ? 2 : 0);
        next.confirmed = (v->flame_confirmed ? 1 : 0) | (v->fall_confirmed ? 2 : 0);
    }
    if (a->armed && recipient_locked(observer.book, observer.recipient))
        live_copy_utf8(next.name, sizeof next.name, g_live.wechats[observer.recipient].display_name);
    if (memcmp(&next, &live_view_locked()->observation, sizeof next)) {
        const bool changed = next.armed != live_view_locked()->observation.armed || next.enabled != live_view_locked()->observation.enabled;
        live_view_set_observation_locked(&next);
        if (changed) live_publish_locked();
    }
}

static void sample(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    /* A release request stops capture before all observations in flight
     * have arrived. Only the ticket's own generation may update its evidence. */
    const uint64_t source = observer.alert ? observer.alert_camera : observer.camera;
    if (observer.enabled && source && event)
        (void)vision_evidence_event(&observer.scene, source, event->data, event->size);
}

static void wake_locked(const live_watch_status_t *s, bool admitted, uint64_t now)
{
    xiaotai_ui_wake_view_t v = live_view_locked()->wake;
    const xiaotai_media_local_status_t *l = &s->local;
    v.threshold_milli = threshold(v.sensitivity);
    v.subscribed = s->config.threshold != 0 && admitted;
    bool requested = live_view_locked()->settings_view.voice_wake;
    v.error = requested ? s->error : 0;
    v.ready = v.subscribed && !v.error;
    v.state = !requested                              ? WAKE_OFF
              : v.error                               ? WAKE_ERROR
              : !v.ready                              ? WAKE_WAITING
              : !l->scores                            ? WAKE_WARMUP
              : l->remaining_ms && !s->config.samples ? WAKE_COOLDOWN
                                                      : WAKE_LISTENING;
    if (v.ready) {
        if (observer.wake_source != s->gen) {
            observer.wake_source = s->gen;
            observer.detections = 0;
        }
        v.gaps = l->gaps;
        v.inferences = l->scores;
        v.valid_samples = l->samples;
        v.score_milli = l->score_ppm / 1000;
        if (v.max_score_milli < v.score_milli) v.max_score_milli = v.score_milli;
        if (l->detections > observer.detections) {
            observer.detections = l->detections;
            if (!observer.wake_deadline && !observer.alert && !g_live.q_count &&
                (live_snap_locked()->actions & (UINT64_C(1) << XIAOTAI_UI_AI_START))) {
                observer.wake_deadline = now + 3000;
                ++v.triggered;
                live_watch_relinquish_owner();
            } else
                ++v.rejected;
        }
    } else
        v.score_milli = 0;
    if (memcmp(&v, &live_view_locked()->wake, sizeof v)) {
        live_view_set_wake_locked(&v);
    }
}

static void evaluate_alarm_locked(uint64_t now)
{
    VisionAlarm *a = &observer.alarm;
    if (!a->armed) return;
    if (!recipient_locked(observer.book, observer.recipient)) {
        disarm(VISION_ALARM_AUTH_LOST);
        return;
    }
    if (observer.alert || !observer.camera) return;
    const VisionMonitorSnapshot *v = &observer.scene.view;
    unsigned candidates = (v->flame_detected ? 1U : 0U) | (v->fall_suspected ? 2U : 0U);
    unsigned confirmed = (v->flame_detected && v->flame_confirmed ? VISION_ALARM_FIRE : 0U) |
                         (v->fall_confirmed ? VISION_ALARM_FALL : 0U);
    uint64_t ticket = vision_alarm_observe(a, now, v->sample_ms, candidates, confirmed);
    if (!ticket) return;
    if (g_live.q_count || live_observation_busy_locked())
        vision_alarm_finish(a, ticket, VISION_ALARM_BUSY);
    else if (!vision_alarm_can_dispatch(a, ticket, now, v->sample_ms, confirmed, v->same_source_fire_ms))
        vision_alarm_finish(a, ticket, VISION_ALARM_EXPIRED);
    else {
        a->claimed = true;
        observer.alert = ticket;
        observer.alert_camera = observer.camera;
        observer.wake_deadline = 0;
        live_watch_relinquish_owner();
    }
}

/* No route is copied into a queue. Recheck the book and the selected row
 * after camera release, immediately before the ordinary owner dial path. */
static void dispatch_trigger_owner(uint64_t now)
{
    live_lock_acquire();
    bool dial = false, wake = false;
    const bool busy = live_observation_busy_locked() || g_live.q_count;
    const bool released = !live_watch_owned_locked();
    if (observer.alert) {
        if (!recipient_locked(observer.book, observer.recipient))
            disarm(VISION_ALARM_AUTH_LOST);
        else if (busy || !observer.enabled || observer.scene.generation != observer.alert_camera ||
                 !vision_alarm_can_continue(&observer.alarm, observer.alert, now, &observer.scene.view)) {
            vision_alarm_finish(&observer.alarm, observer.alert, busy ? VISION_ALARM_BUSY : VISION_ALARM_EXPIRED);
            observer.alert = observer.alert_camera = 0;
        } else if (released) {
            dial = true;
            vision_alarm_finish(&observer.alarm, observer.alert, VISION_ALARM_REQUESTED);
            observer.alert = observer.alert_camera = 0;
        }
    }
    if (observer.wake_deadline) {
        if (busy || dial || now > observer.wake_deadline || !authorized_locked() || !live_snap_locked()->online ||
            !live_view_locked()->settings_view.voice_wake || live_snap_locked()->mic_muted ||
            !(live_snap_locked()->actions & (UINT64_C(1) << XIAOTAI_UI_AI_START)))
            observer.wake_deadline = 0;
        else if (released) {
            wake = true;
            observer.wake_deadline = 0;
        }
    }
    live_lock_release();
#if XIAOTAI_FEATURE_WECHAT && XIAOTAI_FEATURE_VIDEO_CALL
    if (dial)
        live_sess_start_dial_owner(observer.book, observer.recipient, XIAOTAI_UI_WECHAT_VIDEO_DIAL);
#endif
    if (wake)
        live_sess_start_ai_owner();
}

void live_observation_dispatch_owner(const xiaotai_ui_request_t *q)
{
    switch (q->action) {
    case XIAOTAI_UI_ALERT_ARM:
        if (live_action_disabled(q->action)) return;
        observer.book = q->generation;
        observer.recipient = q->value;
        observer.enabled = true;
        vision_alarm_arm(&observer.alarm, xiaotai_time_us() / 1000);
        break;
    case XIAOTAI_UI_ALERT_DISARM:
        disarm(VISION_ALARM_OFF);
        break;
    case XIAOTAI_UI_OBSERVE:
        observer.enabled = q->value != 0;
        if (!q->value) disarm(VISION_ALARM_OFF);
        break;
    case XIAOTAI_UI_SOUND_CONTROL:
        live_sound_control_owner(q);
        break;
    default:
        return;
    }
    live_observation_tick_owner();
}

static void reset_consent_owner(void)
{
    uint32_t epoch = xiaotai_identity_generation();
    if (observer.epoch == epoch) return;
    live_lock_acquire();
    /* Retire every published row before exposing a new identity. Invalidate
     * earlier reads even if the next binding uses the same display name. */
    observer.epoch = 0;
    observer.wake_deadline = 0;
    observer.wake_source = observer.detections = observer.camera = 0;
    observer.scene = (VisionEvidence){.generation = 0};
    live_view_revoke_locked();
    observer.enabled = false;
    disarm(VISION_ALARM_AUTH_LOST);
    live_view_disable_wake_locked();
    live_publish_locked();
    live_lock_release();
    live_sound_revoke_owner();
    live_watch_relinquish_owner();
    live_lock_acquire();
    observer.epoch = epoch;
    live_lock_release();
}

void live_observation_tick_owner(void)
{
    reset_consent_owner();
    live_lock_acquire();
    bool idle = !live_observation_busy_locked() && !observer.wake_deadline && !observer.alert;
    bool admitted = idle && authorized_locked() && live_snap_locked()->online && !live_snap_locked()->mic_muted;
    live_watch_config_t config = {
        .camera = observer.enabled && idle,
        .threshold = admitted && live_view_locked()->settings_view.voice_wake ? threshold(live_view_locked()->wake.sensitivity) * 1000U : 0};
    live_lock_release();
    live_sound_tick_owner(admitted, &config);
    if (!idle) live_watch_relinquish_owner();
    live_watch_status_t sample = {.gen = 0};
    live_watch_tick_owner(&config, &sample);
    live_sound_publish_owner(&sample, admitted);
    uint64_t now = xiaotai_time_us() / 1000;
    uint64_t camera = sample.config.camera && config.camera ? sample.gen : 0;
    if (observer.camera != camera) {
        observer.camera = camera;
        /* While handing the camera to the call, retain only the originating
         * evidence for the final freshness check. Reject a new source. */
        if (camera || !observer.alert) observer.scene = (VisionEvidence){.generation = 0};
    }
    live_lock_acquire();
    evaluate_alarm_locked(now);
    wake_locked(&sample, admitted, now);
    picture_locked(&sample);
    live_lock_release();
    dispatch_trigger_owner(now);
    save_owner(false);
}

xiaotai_err_t live_observation_init(void)
{
    const uint32_t epoch = xiaotai_identity_generation();
    live_choices_t p;
    live_choices_read(&p);
    if (epoch != xiaotai_identity_generation()) return XIAOTAI_ERR_INVALID_STATE;
    memset(&observer, 0, sizeof(observer));
    observer.saved = p;
    live_lock_acquire();
    observer.epoch = epoch;
#ifdef XT_WAKE_MODEL
    const int level = p.level;
#else
    const int level = -1;
#endif
    live_view_init_local_locked(p.brightness, level, p.sensitivity, threshold(p.sensitivity));
    live_lock_release();
    live_sound_init_owner(p.monitor, p.speech, p.cooldown);
    (void)live_apply_output_owner(p.volume, p.muted);
    return xiaotai_event_subscribe(XIAOTAI_EVENT_MEDIA_OBSERVATION, sample, NULL);
}

void live_observation_reset_owner(void)
{
    reset_consent_owner();
    save_owner(true);
    live_watch_reset_owner();
    live_sound_reset_owner();
    disarm(VISION_ALARM_OFF);
    observer.camera = observer.wake_deadline = 0;
    observer.enabled = false;
}

xiaotai_err_t xiaotai_ui_local_revisions(xiaotai_ui_local_revisions_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    bool valid = g_live.registered && !g_live_variant.local_stopping && observer.epoch == xiaotai_identity_generation();
    if (valid) *out = live_view_locked()->local_revisions;
    live_lock_release();
    return valid ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_STATE;
}

static xiaotai_err_t lock_local_view(uint64_t revision, const void *out)
{
    if (!revision || !out) return XIAOTAI_ERR_INVALID_ARG;
    if (!live_lock_try_acquire()) return XIAOTAI_ERR_BUSY;
    if (g_live.registered && !g_live_variant.local_stopping) return XIAOTAI_OK;
    live_lock_release();
    return XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_ui_wake_view(uint64_t revision, xiaotai_ui_wake_view_t *out)
{
    xiaotai_err_t err = lock_local_view(revision, out);
    if (err) return err;
    const live_view_model_t *view = live_view_locked();
    if (revision == view->local_revisions.wake && observer.epoch == xiaotai_identity_generation())
        memcpy(out, &view->wake, sizeof *out);
    else err = XIAOTAI_ERR_INVALID_STATE;
    live_lock_release();
    return err;
}

xiaotai_err_t xiaotai_ui_observation_view(uint64_t revision, xiaotai_ui_observation_view_t *out)
{
    xiaotai_err_t err = lock_local_view(revision, out);
    if (err) return err;
    const live_view_model_t *view = live_view_locked();
    if (revision == view->local_revisions.observation && observer.epoch == xiaotai_identity_generation())
        memcpy(out, &view->observation, sizeof *out);
    else err = XIAOTAI_ERR_INVALID_STATE;
    live_lock_release();
    return err;
}

xiaotai_err_t xiaotai_ui_sound_view(uint64_t revision, xiaotai_ui_sound_view_t *out)
{
    xiaotai_err_t err = lock_local_view(revision, out);
    if (err) return err;
    const live_view_model_t *view = live_view_locked();
    if (revision == view->local_revisions.sound && observer.epoch == xiaotai_identity_generation())
        memcpy(out, &view->sound, sizeof *out);
    else err = XIAOTAI_ERR_INVALID_STATE;
    live_lock_release();
    return err;
}

#endif
