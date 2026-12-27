// SPDX-License-Identifier: MIT
/* Shared with isolated, single-worker replays that supply their own storage. */
void live_view_set_call_camera_off_locked(uint8_t value) { s_view.snap.call_camera_off = value; }
void live_view_set_call_mic_muted_locked(uint8_t value) { s_view.snap.call_mic_muted = value; }
void live_view_set_call_video_dir_locked(uint8_t value) { s_view.snap.call_video_dir = value; }

#if defined(XIAOTAI_LIVE_LOCAL_UI) && XIAOTAI_LIVE_LOCAL_UI
static void advance(uint64_t *n)
{
    if (!++*n) ++*n;
}

void live_view_set_observation_locked(const xiaotai_ui_observation_view_t *value)
{
    s_view.observation = *value;
    advance(&s_view.local_revisions.observation);
}

void live_view_set_wake_locked(const xiaotai_ui_wake_view_t *value)
{
    s_view.wake = *value;
    advance(&s_view.local_revisions.wake);
}

void live_view_set_sound_locked(const xiaotai_ui_sound_view_t *value)
{
    s_view.sound = *value;
    advance(&s_view.local_revisions.sound);
}

void live_view_revoke_locked(void)
{
    s_view.observation = (xiaotai_ui_observation_view_t){0};
    s_view.wake = (xiaotai_ui_wake_view_t){.sensitivity = s_view.wake.sensitivity};
    advance(&s_view.local_revisions.observation);
    advance(&s_view.local_revisions.wake);
    advance(&s_view.local_revisions.sound);
}

void live_view_disable_wake_locked(void)
{
    if (s_view.settings_view.voice_wake) {
        s_view.settings_view.voice_wake = 0;
        advance(&s_view.snap.settings_revision);
    }
}

void live_view_init_local_locked(uint8_t brightness, int level, uint8_t sensitivity, uint16_t milli)
{
    s_view.settings_view.brightness_percent = brightness;
    s_view.settings_view.voice_wake = level > 0;
    if (level < 0) {
        s_view.settings_view.supported_mask &=
            ~((1U << XIAOTAI_UI_SETTING_VOICE_WAKE) | (1U << XIAOTAI_UI_SETTING_WAKE_SENSITIVITY));
    }
    s_view.wake.sensitivity = sensitivity;
    s_view.wake.threshold_milli = milli;
    s_view.local_revisions = (xiaotai_ui_local_revisions_t){.wake = 1, .observation = 1, .sound = 1};
}

#endif
