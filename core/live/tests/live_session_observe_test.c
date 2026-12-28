// SPDX-License-Identifier: MIT
/* Owner replay only. Replace the hardware, notifications and outgoing
 * sessions. No RTC, service credentials or contact routes are used. */
#include "live_session_internal.h"

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
#include "live_watch.h"
#include "live_choices.h"
#include "local.h"
#include "scene_evidence.h"
#include "xiaotai/media_control.h"
#include "vision_alarm.h"
#include "xiaotai/identity.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "view_model_fixture.h"

static live_state_t state;
live_variant_t g_live_variant;
static uint32_t epoch = 1;
static uint64_t generation = 10, detections;
static int64_t now = 1000000;
static bool locked, held, releasing;
static unsigned calls, wakes, revoked, writes;
static xiaotai_event_fn_t observe_sample;
static live_choices_t saved = {.volume = 37, .brightness = 24, .sensitivity = 85, .cooldown = 30};

live_state_t *live_state_ptr(void)
{
    return &state;
}
void live_lock_acquire(void)
{
    assert(!locked);
    locked = true;
}
bool live_lock_try_acquire(void)
{
    if (locked) return false;
    live_lock_acquire();
    return true;
}
void live_lock_release(void)
{
    assert(locked);
    locked = false;
}
void live_publish_locked(void)
{
    assert(locked);
}
int64_t __wrap_xiaotai_time_us(void)
{
    return now;
}
uint32_t xiaotai_identity_generation(void)
{
    return epoch;
}
void live_choices_read(live_choices_t *p)
{
    *p = saved;
}
xiaotai_err_t live_choices_write(const live_choices_t *p, uint32_t auth)
{
    assert(!locked && auth == epoch);
    ++writes;
    saved = *p;
    return XIAOTAI_OK;
}
bool live_apply_output_owner(unsigned v, bool muted)
{
    s_view.snap.volume_percent = v;
    s_view.snap.muted = muted;
    return true;
}
bool live_sess_system_busy_locked(void)
{
    assert(locked);
    return false;
}
void live_copy_utf8(char *out, size_t size, const char *s)
{
    snprintf(out, size, "%s", s);
}
void live_sess_start_dial_owner(uint64_t book, uint16_t index, uint8_t type)
{
    assert(!locked && !held && s_view.snap.online && s_view.snap.binding.state == XIAOTAI_UI_BOUND);
    assert(book == s_view.snap.contacts_generation && index == 0 && type == XIAOTAI_UI_WECHAT_VIDEO_DIAL);
    ++calls;
}
void live_sess_start_ai_owner(void)
{
    assert(!locked && !held && s_view.snap.online && !s_view.snap.mic_muted && s_view.settings_view.voice_wake);
    ++wakes;
}
xiaotai_err_t xiaotai_event_subscribe(const char *name, xiaotai_event_fn_t fn, void *ctx)
{
    assert(!ctx && !strcmp(name, XIAOTAI_EVENT_MEDIA_OBSERVATION));
    observe_sample = fn;
    return XIAOTAI_OK;
}
void live_sound_init_owner(bool a, bool b, uint16_t cd)
{
    assert(!a && !b);
    s_view.sound.cooldown_s = cd;
}
void live_sound_revoke_owner(void)
{
    ++revoked;
}
void live_sound_control_owner(const xiaotai_ui_request_t *r)
{
    (void)r;
    assert(0);
}
void live_sound_reset_owner(void) {}
void live_sound_tick_owner(bool idle, live_watch_config_t *cfg)
{
    (void)idle;
    (void)cfg;
}
void live_sound_publish_owner(const live_watch_status_t *s, bool idle)
{
    (void)s;
    (void)idle;
}
xiaotai_err_t live_sound_check_locked(const xiaotai_ui_request_t *q)
{
    (void)q;
    return XIAOTAI_OK;
}
void live_sound_options_locked(bool *a, bool *b, uint16_t *cd)
{
    *a = *b = false;
    *cd = s_view.sound.cooldown_s;
}
bool live_watch_owned_locked(void)
{
    assert(locked);
    return held;
}
void live_watch_relinquish_owner(void)
{
    if (held) releasing = true;
}
void live_watch_reset_owner(void)
{
    held = false;
}
void live_watch_tick_owner(const live_watch_config_t *cfg, live_watch_status_t *status)
{
    assert(!locked);
    if (!releasing && (cfg->camera || cfg->threshold)) {
        held = true;
        status->config = *cfg;
        status->gen = generation;
        status->local.scores = detections;
        status->local.detections = detections;
    }
}

static void release(void)
{
    assert(held && releasing);
    held = releasing = false;
    ++generation;
    detections = 0;
    live_observation_tick_owner();
}
static xiaotai_err_t submit(uint8_t action, uint16_t value, uint64_t revision)
{
    const xiaotai_ui_request_t q = {.action = action, .value = value, .generation = revision};
    live_lock_acquire();
    xiaotai_err_t rc = live_observation_target_locked(&q);
    live_lock_release();
    if (!rc) live_observation_dispatch_owner(&q);
    return rc;
}
static void arm(void)
{
    now += 100000;
    assert(!submit(XIAOTAI_UI_ALERT_ARM, 0, s_view.snap.contacts_generation));
    assert(s_view.observation.enabled && s_view.observation.armed && held && !releasing);
    assert(!strcmp(s_view.observation.name, "fixture"));
}
/* Exercise the real evidence and alarm path, including the last frame
 * already in transit when the camera owner relinquishes its lease. */
static void publish(uint64_t gen, unsigned seq, float score)
{
    const xiaotai_media_observation_t event = {
        .version = XIAOTAI_MEDIA_OBSERVATION_VERSION, .bytes = sizeof(event),
        .generation = gen, .sequence = seq, .sampled_ms = now / 1000,
        .flags = XIAOTAI_MEDIA_OBSERVATION_CONTINUOUS | XIAOTAI_MEDIA_OBSERVATION_CHANGED |
                 XIAOTAI_MEDIA_OBSERVATION_PERIODIC,
        .spatial = score, .temporal = score,
    };
    const xiaotai_event_t e = {.data = &event, .size = sizeof(event)};
    observe_sample(&e, NULL);
}

static void trigger(uint64_t gen)
{
    for (unsigned seq = 1; seq <= 5; ++seq) {
        now += 250000;
        publish(gen, seq, 0.9f);
        live_observation_tick_owner();
        if (seq < 5) assert(!releasing);
    }
}

int main(void)
{
    state.registered = true;
    s_view.snap.online = true;
    s_view.snap.binding.state = XIAOTAI_UI_BOUND;
    s_view.snap.wechat_count = state.wechat_entry_count = 1;
    s_view.snap.contacts_generation = 123;
    s_view.snap.actions = UINT64_C(1) << XIAOTAI_UI_AI_START;
    strcpy(state.wechats[0].display_name, "fixture");
    state.has_wechat = true;
    assert(!live_observation_init());
    live_observation_tick_owner();
    assert(!held && !writes && !s_view.observation.enabled && !s_view.settings_view.voice_wake);
    assert(s_view.snap.volume_percent == 37 && s_view.settings_view.brightness_percent == 24);
    if (!XIAOTAI_FEATURE_VIDEO_CALL || !XIAOTAI_FEATURE_WECHAT) {
        state.wechats[0].legacy_first = true;
        live_lock_acquire();
        const uint64_t mask = live_observation_actions_locked(false);
        live_lock_release();
        assert(!(mask & (UINT64_C(1) << XIAOTAI_UI_ALERT_ARM)));
        assert(mask & (UINT64_C(1) << XIAOTAI_UI_OBSERVE));
        assert(submit(XIAOTAI_UI_ALERT_ARM, 0, 123) == XIAOTAI_ERR_NOT_SUPPORTED);
        assert(!s_view.observation.armed && !held && !calls);
        return 0;
    }
    assert(submit(XIAOTAI_UI_ALERT_ARM, 0, 122) == XIAOTAI_ERR_INVALID_STATE);
    assert(submit(XIAOTAI_UI_ALERT_ARM, 1, 123) == XIAOTAI_ERR_INVALID_STATE);
    /* No fallback based solely on an index or the presence of a book. */
    assert(submit(XIAOTAI_UI_ALERT_ARM, 0, 123) == XIAOTAI_ERR_INVALID_STATE);
    assert(!s_view.observation.armed && !held && !calls);
    state.wechats[0].legacy_first = true;
    arm();
    trigger(generation - 1);
    assert(!releasing);
    trigger(generation);
    assert(releasing && !calls);
    ++s_view.snap.contacts_generation;
    release();
    assert(!calls && !s_view.observation.armed && !*s_view.observation.name);
    state.wechats[0].legacy_first = false;
    state.wechats[0].has_opaque_ref = true;
    state.wechats[0].opaque_ref.opaque[0] = 1U;
    arm();
    trigger(generation);
    assert(releasing);
    assert(!submit(XIAOTAI_UI_ALERT_DISARM, 0, 0));
    release();
    assert(!calls && !s_view.observation.armed);
    arm();
    trigger(generation);
    assert(releasing);
    now += 751000;
    release();
    assert(!calls);
    assert(!submit(XIAOTAI_UI_ALERT_DISARM, 0, 0));
    arm();
    trigger(generation);
    assert(releasing);
    now += 5100000;
    release();
    assert(!calls);
    assert(!submit(XIAOTAI_UI_ALERT_DISARM, 0, 0));
    arm();
    trigger(generation);
    assert(releasing && !calls);
    now += 200000;
    live_observation_tick_owner();
    assert(held && releasing && !calls);
    publish(generation, 6, 0.0f);
    release();
    assert(!calls);
    assert(!submit(XIAOTAI_UI_ALERT_DISARM, 0, 0));
    arm();
    trigger(generation);
    assert(releasing);
    live_observation_tick_owner();
    /* Neither a different generation nor a duplicate can revoke this ticket. */
    publish(generation - 1, 6, 0.0f);
    publish(generation, 5, 0.0f);
    release();
    assert(calls == 1);
    live_observation_tick_owner();
    assert(calls == 1);
    assert(!submit(XIAOTAI_UI_OBSERVE, 0, 0));
    if (held) {
        live_watch_relinquish_owner();
        release();
    }
    assert(!s_view.observation.armed && !s_view.observation.enabled);

    s_view.settings_view.voice_wake = 1;
    ++detections;
    live_observation_tick_owner();
    assert(releasing && !wakes);
    s_view.snap.mic_muted = 1;
    release();
    assert(!wakes && !s_view.wake.subscribed);
    s_view.snap.mic_muted = 0;
    ++detections;
    live_observation_tick_owner();
    assert(releasing && !wakes);
    release();
    assert(wakes == 1);
    live_observation_tick_owner();
    assert(wakes == 1);
    arm();
    trigger(generation);
    xiaotai_ui_local_revisions_t prev;
    assert(!xiaotai_ui_local_revisions(&prev));
    xiaotai_ui_observation_view_t out;
    assert(!xiaotai_ui_observation_view(prev.observation, &out));
    assert(s_view.wake.triggered);
    ++epoch;
    assert(xiaotai_ui_observation_view(prev.observation, &out) == XIAOTAI_ERR_INVALID_STATE);
    release();
    xiaotai_ui_wake_view_t w;
    assert(!s_view.wake.triggered && !s_view.wake.subscribed && !s_view.wake.valid_samples);
    assert(xiaotai_ui_wake_view(prev.wake, &w) == XIAOTAI_ERR_INVALID_STATE);
    assert(!s_view.settings_view.voice_wake && !s_view.observation.armed && !s_view.observation.enabled);
    assert(!*s_view.observation.name && revoked == 1 && calls == 1 && wakes == 1);
    assert(xiaotai_ui_observation_view(prev.observation, &out) == XIAOTAI_ERR_INVALID_STATE);
    live_observation_reset_owner();
    assert(!locked && !held && !saved.level);
    puts("observation, disarm, contact, consent and handoff replay passed");
    return 0;
}
#endif /* XIAOTAI_LIVE_LOCAL_UI */
