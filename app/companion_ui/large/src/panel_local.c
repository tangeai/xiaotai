// SPDX-License-Identifier: MIT
#include "panel_private.h"
#include "companion_actions.h"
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

/* Keep the designer's private enum independent of the public contract. */
static const uint8_t security_ids[] = {
    [APP_WIFI_OPEN] = XIAOTAI_UI_WIFI_OPEN,         [APP_WIFI_WPA_PSK] = XIAOTAI_UI_WIFI_WPA_PSK,
    [APP_WIFI_WPA2_PSK] = XIAOTAI_UI_WIFI_WPA2_PSK, [APP_WIFI_WPA_WPA2] = XIAOTAI_UI_WIFI_WPA_WPA2,
    [APP_WIFI_WPA3] = XIAOTAI_UI_WIFI_WPA3,         [APP_WIFI_WPA2_WPA3] = XIAOTAI_UI_WIFI_WPA2_WPA3};

static AppWifiSecurity security_from_view(uint8_t id)
{
    for (size_t i = 0; i < sizeof security_ids; ++i)
        if (security_ids[i] == id) return (AppWifiSecurity)i;
    return APP_WIFI_UNSUPPORTED;
}

int panel_network(const xiaotai_ui_snapshot_t *s, AppNetworkSnapshot *out)
{
    if (!s->network_revision) {
        *out = (AppNetworkSnapshot){.state = APP_NETWORK_STARTING};
        return 0;
    }
    xiaotai_ui_network_view_t net;
    int rc = panel_status(xiaotai_ui_network_view(s->network_revision, &net));
    if (rc) return rc;
    xiaotai_ui_wifi_view_t info = {0};
    rc = panel_status(xiaotai_ui_wifi_view(s->network_revision, &info));
    if (rc && rc != -ENOTSUP) return rc;
    AppNetworkSnapshot data = {.state = net.connected ? APP_NETWORK_CONNECTED : APP_NETWORK_DISCONNECTED,
                               .scanning = info.scanning,
                               .connecting = info.connecting,
                               .automatic_connecting = info.automatic,
                               .has_ip = net.has_ipv4,
                               .list_revision = info.list_revision,
                               .current_security = security_from_view(info.current_security),
                               .forget_generation = info.forget_sequence,
                               .manual_wrong_key_generation = info.rejected_sequence,
                               .forget_result = panel_status(info.forget_error)};
    COPY(data.current_ssid, net.ssid);
    COPY(data.ipv4, net.ipv4);
    COPY(data.connecting_ssid, info.candidate);
    if (info.submission_error)
        COPY(data.status, "网络列表已更新，请重试");
    else if (info.connect_error && !net.connected && !info.connecting)
        COPY(data.status, "连接失败，请检查网络");
    else if (info.scan_error && !info.scanning)
        COPY(data.status, "扫描失败，请重试");
    for (uint16_t i = 0; i < info.count && i < APP_WIFI_MAX_APS; ++i) {
        xiaotai_ui_wifi_row_t row;
        rc = panel_status(xiaotai_ui_wifi_row(info.list_revision, i, &row));
        if (rc) return rc;
        AppWifiAccessPoint *ap = &data.aps[data.ap_count++];
        ap->signal_dbm = row.rssi_dbm;
        ap->security = row.supported ? security_from_view(row.security) : APP_WIFI_UNSUPPORTED;
        ap->list_revision = info.list_revision;
        ap->saved = row.saved;
        COPY(ap->ssid, row.ssid);
        if (!strcmp(ap->ssid, net.ssid) && ap->security == data.current_security) data.saved = ap->saved;
    }
    *out = data;
    return 0;
}

int panel_network_known(const char *ssid, AppWifiSecurity security)
{
    xiaotai_ui_snapshot_t s;
    AppNetworkSnapshot net;
    if (!ssid || !ssid[0] || panel_peek(&s) || panel_network(&s, &net)) return 0;
    for (size_t i = 0; i < net.ap_count; ++i)
        if (net.aps[i].security == security && !strcmp(net.aps[i].ssid, ssid)) return net.aps[i].saved;
    return 0;
}

int panel_provision(AppWifiOperation op, const char *ssid, AppWifiSecurity mode, bool option, const char *key,
                    uint64_t shown)
{
    if (op == UI_WIFI_SCAN) return panel_action(XIAOTAI_UI_WIFI_SCAN, 0, 0);
    if (!ssid || !*ssid || strlen(ssid) > 32 || (key && strlen(key) > 64) ||
        (unsigned)mode >= APP_WIFI_UNSUPPORTED || (unsigned)op > UI_WIFI_FORGET)
        return -EINVAL;
    xiaotai_ui_snapshot_t s;
    xiaotai_ui_wifi_view_t info;
    int rc = panel_peek(&s);
    if (rc || !s.network_revision) return rc ? rc : -ESTALE;
    rc = panel_status(xiaotai_ui_wifi_view(s.network_revision, &info));
    if (rc) return rc;
    if (!(op == UI_WIFI_CONNECT && option) && (!shown || shown != info.list_revision)) return -ESTALE;
    xiaotai_ui_request_t request = {.version = XIAOTAI_UI_CONTRACT_VERSION,
                                    .size = sizeof(request),
                                    .action = XIAOTAI_UI_WIFI_PROFILE,
                                    .generation = op == UI_WIFI_CONNECT && option ? 0 : shown,
                                    .value = op == UI_WIFI_CONNECT ? XIAOTAI_UI_WIFI_JOIN
                                             : op == UI_WIFI_SAVED ? XIAOTAI_UI_WIFI_REUSE
                                                                   : XIAOTAI_UI_WIFI_FORGET};
    xiaotai_ui_wifi_profile_t form = {.security = security_ids[mode],
                                      .hidden = op == UI_WIFI_CONNECT && option,
                                      .confirm_current = op == UI_WIFI_FORGET && option};
    COPY(form.ssid, ssid);
    if (key) COPY(form.password, key);
    rc = panel_status(xiaotai_ui_post_wifi_local(&request, &form));
    companion_wipe(&form, sizeof(form));
    return rc;
}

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
    if (!read->wake && !read->vision && !read->alarm && !read->recognition) return 0;
    xiaotai_ui_local_revisions_t versions;
    int status = panel_status(xiaotai_ui_local_revisions(&versions));
    if (status) return status;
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
    if (read->vision || read->alarm) {
        xiaotai_ui_observation_view_t v;
        int rc =
            versions.observation ? panel_status(xiaotai_ui_observation_view(versions.observation, &v)) : -ENOTSUP;
        if (rc) return rc;
        unsigned fire = 0, fall = 0;
        unsigned fire_score = 0, fall_score = 0;
        for (unsigned i = 0; i < XIAOTAI_UI_OBSERVATION_SLOTS; ++i) {
            if (v.slots[i].event_id == VISION_ALARM_FIRE) {
                fire = 1U << i;
                fire_score = v.slots[i].score_milli / 10;
            } else if (v.slots[i].event_id == VISION_ALARM_FALL) {
                fall = 1U << i;
                fall_score = v.slots[i].score_milli / 10;
            }
        }
        if (read->vision)
            *read->vision = (VisionMonitorSnapshot){.state = (VisionMonitorState)v.state,
                                                    .error = rc ? rc : panel_status(v.error),
                                                    .enabled = v.enabled,
                                                    .flame_available = !!(v.available & fire),
                                                    .fall_available = !!(v.available & fall),
                                                    .flame_detected = !!(v.detected & fire),
                                                    .fall_suspected = !!(v.detected & fall),
                                                    .flame_confirmed = !!(v.confirmed & fire),
                                                    .fall_confirmed = !!(v.confirmed & fall),
                                                    .flame_candidate_percent = fire_score,
                                                    .fall_percent = fall_score};
        if (read->alarm) {
            *read->alarm = (AppVisionAlarmSnapshot){.armed = v.armed,
                                                    .kind = ((v.reason & fire) ? VISION_ALARM_FIRE : 0) |
                                                            ((v.reason & fall) ? VISION_ALARM_FALL : 0),
                                                    .status = (VisionAlarmStatus)v.alert_state};
            COPY(read->alarm->name, v.name);
        }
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

int panel_replay_result(uint64_t revision, uint16_t row)
{
    return sound_control(XIAOTAI_UI_SOUND_REPLAY, row, revision);
}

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

int panel_monitor(AppMonitorControl op, int value)
{
    if ((unsigned)value > UINT16_MAX) return -EINVAL;
    switch (op) {
    case UI_MONITOR_VISION:
        return panel_action(XIAOTAI_UI_OBSERVE, 0, value);
    case UI_MONITOR_VISION_LEAVE: {
        /* An armed alert must survive leaving the preview. Only an
         * explicit disarm or switch-off may stop it. */
        xiaotai_ui_local_revisions_t revisions;
        xiaotai_ui_observation_view_t state;
        if (xiaotai_ui_local_revisions(&revisions) || !revisions.observation ||
            xiaotai_ui_observation_view(revisions.observation, &state))
            return -ESTALE;
        return state.armed || !state.enabled ? 0 : panel_action(XIAOTAI_UI_OBSERVE, 0, 0);
    }
    case UI_MONITOR_ALARM_DISARM:
        return panel_action(XIAOTAI_UI_ALERT_DISARM, 0, 0);
    case UI_MONITOR_WAKEWORD:
        return set_wake((uint16_t)value);
    case UI_MONITOR_RECOGNITION_PAGE:
        if (!value) return 0;
        /* Opening a page can refresh policy, never enable a sensor. */
        return sound_control(XIAOTAI_UI_SOUND_REFRESH, 0, 0);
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
        return panel_replay_result(view.results_revision, value);
    }
    default:
        return -EINVAL;
    }
}

int panel_arm_alarm(int index, uint64_t epoch, uint64_t generation)
{
    xiaotai_ui_snapshot_t s;
    if (index < 0 || !generation || panel_peek(&s) || s.binding.state != XIAOTAI_UI_BOUND ||
        s.contacts_generation != generation || s.wechat_count <= index || epoch != generation)
        return -ESTALE;
    return panel_action(XIAOTAI_UI_ALERT_ARM, generation, index);
}
