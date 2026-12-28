// SPDX-License-Identifier: MIT
#include "panel_private.h"
#include "companion_actions.h"
#include "companion_modes.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

static void copy_string(char *dst, size_t n, const char *src)
{
    size_t len = strlen(src);
    if (len >= n) {
        len = n - 1;
        while (len && (src[len] & 0xc0) == 0x80) --len;
    }
    memcpy(dst, src, len);
    dst[len] = 0;
}
#define COPY(dst, src) copy_string((dst), sizeof(dst), (src))

static const char *result_status(uint8_t value)
{
    static const char *const names[] = {"", "pending", "ready", "unavailable", "failed", "expired"};
    return value < sizeof names / sizeof names[0] ? names[value] : "";
}

static int sound_view(const xiaotai_ui_snapshot_t *s, uint64_t revision, AppRecognitionSnapshot *out)
{
    xiaotai_ui_sound_view_t v;
    int rc = panel_status(xiaotai_ui_sound_view(revision, &v));
    if (rc) return rc;
    *out = (AppRecognitionSnapshot){.revision = revision,
                                    .binding_epoch = s->binding.generation,
                                    .bound = s->binding.state == XIAOTAI_UI_BOUND,
                                    .state = (AppRecognitionState)v.state,
                                    .config_revision = v.config_revision,
                                    .config_valid = v.config_valid,
                                    .remaining = v.remaining,
                                    .cooldown_remaining_ms = v.cooldown_ms,
                                    .cooldown_seconds = v.cooldown_s,
                                    .preroll_ms = v.preroll_ms,
                                    .event_ms = v.event_ms,
                                    .requested_enabled = v.requested,
                                    .enabled = v.enabled,
                                    .runtime_active = v.running,
                                    .configured = v.configured,
                                    .effective_enabled = v.allowed,
                                    .aed_ready = v.detector_ready,
                                    .speech_enabled = v.speech_enabled,
                                    .speech_playing = v.speech_playing,
                                    .speech_available = v.speech_available,
                                    .results_revision = v.results_revision,
                                    .has_current_task = !!v.count,
                                    .pending_segments = v.pending,
                                    .active_tasks = v.active,
                                    .current_task = {.result_count = v.count}};
    snprintf(out->current_task.request_id, sizeof(out->current_task.request_id), "%llu",
             (unsigned long long)v.results_revision);
    if (v.error) COPY(out->error, v.error == XIAOTAI_ERR_NOT_ALLOWED ? "not_allowed" : "service_unavailable");
    return 0;
}

static int sound_text(uint64_t revision, unsigned row, uint8_t field, uint8_t label, char *dst, size_t cap)
{
    uint16_t offset = 0;
    do {
        xiaotai_ui_sound_text_t chunk;
        int rc = panel_status(xiaotai_ui_sound_text(revision, row, field, label, offset, &chunk));
        if (rc) return rc;
        size_t count = strlen(chunk.text);
        if (offset + count >= cap || (chunk.next && (!count || chunk.next != offset + count))) return -EINVAL;
        memcpy(dst + offset, chunk.text, count + 1);
        offset = chunk.next;
    } while (offset);
    return 0;
}

int panel_recognition_result(uint64_t revision, unsigned row, AppRecognitionResult *out)
{
    if (!out || row >= APP_RECOGNITION_MAX_RESULTS) return -EINVAL;
    xiaotai_ui_sound_result_t item;
    int rc = panel_status(xiaotai_ui_sound_result(revision, row, &item));
    if (rc) return rc;
    *out = (AppRecognitionResult){.has_result = item.has_result,
                                  .has_alarm = item.has_alarm,
                                  .alarm = item.alarm,
                                  .speech_ready = item.speech_ready,
                                  .label_count = item.label_count};
    snprintf(out->item_id, sizeof(out->item_id), "%llu-%u", (unsigned long long)revision, row);
    COPY(out->scheme_name, item.name);
    COPY(out->status, result_status(item.status));
    COPY(out->speech_status, result_status(item.speech_status));
    if (item.label_count > APP_RECOGNITION_MAX_LABELS) return -EINVAL;
    rc = sound_text(revision, row, XIAOTAI_UI_SOUND_SUMMARY, 0, out->summary, sizeof(out->summary));
    if (!rc)
        rc = sound_text(revision, row, XIAOTAI_UI_SOUND_UNCERTAINTY, 0, out->uncertainty, sizeof(out->uncertainty));
    for (uint8_t i = 0; !rc && i < item.label_count; ++i)
        rc = sound_text(revision, row, XIAOTAI_UI_SOUND_LABEL, i, out->labels[i], sizeof(out->labels[i]));
    if (rc) companion_wipe(out, sizeof(*out));
    return rc;
}

int panel_sensors(const xiaotai_ui_snapshot_t *s, const AppUiRead *read)
{
#if !XIAOTAI_FEATURE_AI_TALK
    if (read->wake) return -ENOTSUP;
#endif
    if (!read->wake && !read->vision && !read->recognition) return 0;
    xiaotai_ui_local_revisions_t versions;
    int status = panel_status(xiaotai_ui_local_revisions(&versions));
    if (status) return status;
#if XIAOTAI_FEATURE_AI_TALK
    if (read->wake) {
        xiaotai_ui_settings_view_t settings = {0};
        if (s->settings_revision) {
            status = panel_status(xiaotai_ui_settings_view(s->settings_revision, &settings));
            if (status) return status;
        }
        xiaotai_ui_wake_view_t v = {0};
        int rc = versions.wake ? panel_status(xiaotai_ui_wake_view(versions.wake, &v)) : -ENOTSUP;
        if (rc && rc != -ENOTSUP) return rc;
        if (!(settings.supported_mask & (1U << XIAOTAI_UI_SETTING_VOICE_WAKE))) rc = -ENOTSUP;
        *read->wake = (AppWakewordSnapshot){.requested = !!settings.voice_wake,
                                            .ready = v.ready,
                                            .subscribed = v.subscribed,
                                            .sensitivity = !settings.voice_wake   ? APP_WAKEWORD_SENSITIVITY_OFF
                                                           : v.sensitivity >= 75 ? APP_WAKEWORD_SENSITIVITY_HIGH
                                                           : v.sensitivity <= 25 ? APP_WAKEWORD_SENSITIVITY_LOW
                                                                                 : APP_WAKEWORD_SENSITIVITY_MEDIUM,
                                            .state = (AppWakewordState)v.state,
                                            .triggered = v.triggered,
                                            .rejected = v.rejected,
                                            .gaps = v.gaps,
                                            .valid_samples = v.valid_samples,
                                            .inferences = v.inferences,
                                            .inference_total_us = v.inference_total_us,
                                            .inference_max_us = v.inference_max_us,
                                            .arena_used = v.working_bytes,
                                            .arena_capacity = v.budget_bytes,
                                            .error = rc ? rc : panel_status(v.error),
                                            .pcm_peak = v.pcm_peak,
                                            .score = v.score_milli / 1000.f,
                                            .max_score = v.max_score_milli / 1000.f,
                                            .threshold = v.threshold_milli / 1000.f};
    }
#endif
    if (read->vision) {
        xiaotai_ui_observation_view_t v;
        int rc =
            versions.observation ? panel_status(xiaotai_ui_observation_view(versions.observation, &v)) : -ENOTSUP;
        if (rc) return rc;
        unsigned fire = 0, fall = 0;
        for (unsigned i = 0; i < XIAOTAI_UI_OBSERVATION_SLOTS; ++i) {
            if (v.slots[i].event_id == VISION_ALARM_FIRE) {
                fire = 1U << i;
            } else if (v.slots[i].event_id == VISION_ALARM_FALL) {
                fall = 1U << i;
            }
        }
        *read->vision = (VisionMonitorSnapshot){
            .state = (VisionMonitorState)v.state,
            .error = panel_status(v.error),
            .enabled = v.enabled,
            .flame_available = !!(v.available & fire),
            .fall_available = !!(v.available & fall),
            .flame_confirmed = !!(v.confirmed & fire),
            .fall_confirmed = !!(v.confirmed & fall)};
    }
    if (!read->recognition) return 0;
    if (!versions.sound) return -ENOTSUP;
    return sound_view(s, versions.sound, read->recognition);
}

static int sound_control(uint8_t sub, uint16_t value, uint64_t revision)
{
    xiaotai_ui_local_revisions_t versions;
    xiaotai_ui_sound_view_t view;
    int rc = panel_status(xiaotai_ui_local_revisions(&versions));
    if (rc) return rc;
    if (!versions.sound) return -ENOTSUP;
    rc = panel_status(xiaotai_ui_sound_view(versions.sound, &view));
    if (rc) return rc;
    if (!(view.controls & (1U << sub))) return -ENOTSUP;
    if (sub == XIAOTAI_UI_SOUND_REPLAY && (!revision || revision != view.results_revision || value >= view.count))
        return -ESTALE;
    return panel_status(companion_post_action(XIAOTAI_UI_SOUND_CONTROL, revision, value, sub, NULL));
}

#if XIAOTAI_FEATURE_AI_TALK
static int set_wake(uint16_t level)
{
    xiaotai_ui_snapshot_t s;
    int rc = panel_peek(&s);
    if (rc) return rc;
    xiaotai_ui_settings_view_t settings;
    rc = panel_status(xiaotai_ui_settings_view(s.settings_revision, &settings));
    if (rc) return rc;
    if (!(settings.supported_mask & (1U << XIAOTAI_UI_SETTING_VOICE_WAKE))) return -ENOTSUP;
    if (level) {
        if (!(settings.supported_mask & (1U << XIAOTAI_UI_SETTING_WAKE_SENSITIVITY))) return -ENOTSUP;
        static const uint16_t scale[] = {0, 100, 50, 1};
        if (level > APP_WAKEWORD_SENSITIVITY_LOW) return -EINVAL;
        rc = panel_status(companion_post_action(XIAOTAI_UI_SETTING_SET, 0, scale[level],
                                                XIAOTAI_UI_SETTING_WAKE_SENSITIVITY, NULL));
        if (rc || settings.voice_wake) return rc;
    }
    return panel_status(
        companion_post_action(XIAOTAI_UI_SETTING_SET, 0, !!level, XIAOTAI_UI_SETTING_VOICE_WAKE, NULL));
}
#endif

int panel_monitor(AppMonitorControl op, int value)
{
    if ((unsigned)value > UINT16_MAX) return -EINVAL;
    switch (op) {
#if XIAOTAI_FEATURE_AI_TALK
    case UI_MONITOR_WAKEWORD:
        return set_wake((uint16_t)value);
#endif
    case UI_MONITOR_RECOGNITION_REFRESH:
        return sound_control(XIAOTAI_UI_SOUND_REFRESH, 0, 0);
    case UI_MONITOR_SOUND:
        return sound_control(XIAOTAI_UI_SOUND_ENABLE, value, 0);
    case UI_MONITOR_SPEECH:
        return sound_control(XIAOTAI_UI_SOUND_SPEECH, value, 0);
    case UI_MONITOR_COOLDOWN:
        return sound_control(XIAOTAI_UI_SOUND_COOLDOWN, value, 0);
    case UI_MONITOR_STOP_SPEECH:
        return sound_control(XIAOTAI_UI_SOUND_STOP, 0, 0);
    case UI_MONITOR_REPLAY: {
        xiaotai_ui_local_revisions_t versions;
        xiaotai_ui_sound_view_t view;
        if (xiaotai_ui_local_revisions(&versions) || !versions.sound || xiaotai_ui_sound_view(versions.sound, &view))
            return -ESTALE;
        return sound_control(XIAOTAI_UI_SOUND_REPLAY, value, view.results_revision);
    }
    default:
        return -EINVAL;
    }
}
