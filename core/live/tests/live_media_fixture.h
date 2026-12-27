// SPDX-License-Identifier: MIT
#pragma once
/* Media control doubles shared by the live business replays. */
/* Model the output reservation and require exact cancellation, even across reset. */
static uint64_t last_tone;
static _Atomic uint64_t tone, mixed_into;
static atomic_uint tone_asset;
static atomic_uint unsupported_prompts, unsupported_mixes;

static xiaotai_media_status_t unsupported_prompt(uint64_t gen, uint32_t id, const xiaotai_media_prompt_options_t *opts)
{
    assert(gen && id == XIAOTAI_MEDIA_PROMPT_RINGTONE && opts);
    ++unsupported_prompts;
    return XIAOTAI_MEDIA_UNSUPPORTED;
}

static xiaotai_media_status_t unsupported_mix(uint64_t session, uint64_t gen, uint32_t id, uint32_t gap)
{
    (void)gap;
    assert(session && gen && id == XIAOTAI_MEDIA_PROMPT_RINGTONE);
    ++unsupported_mixes;
    return XIAOTAI_MEDIA_UNSUPPORTED;
}

static xiaotai_media_status_t fm_prompt(uint64_t gen, uint32_t id, const xiaotai_media_prompt_options_t *opts)
{
    assert(xiaotai_on_owner() && gen > last_tone && !tone && !mixed_into);
    assert(opts && !opts->repeat_count && !opts->min_volume_pct);
    tone_asset = id;
    tone = last_tone = gen;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_cancel(uint64_t gen)
{
    assert(gen && gen == tone && !mixed_into);
    tone = tone_asset = 0;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_mix(uint64_t session, uint64_t gen, uint32_t id, uint32_t gap)
{
    (void)gap;
    assert(xiaotai_on_owner() && session && gen > last_tone && !tone && !mixed_into);
    assert(id == XIAOTAI_MEDIA_PROMPT_RINGTONE && g_media.start_status == XIAOTAI_MEDIA_OK);
    mixed_into = session;
    tone = last_tone = gen;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_unmix(uint64_t session, uint64_t gen)
{
    assert(session && session == mixed_into && gen && gen == tone);
    mixed_into = tone = 0;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_prepare(uint64_t generation, const xiaotai_media_config_t *config,
                                         xiaotai_playback_policy_t policy, xiaotai_h264_profile_t profile)
{
    assert(!tone);
    if (g_media.check_view) {
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING && generation == g_cloud.last_rtc_gen);
        assert(config->capture && config->transmit && config->decode_audio && config->playback);
        assert(config->video == XIAOTAI_VIDEO_H264 && policy == XIAOTAI_PLAYBACK_DEFAULT && profile == XIAOTAI_H264_LIVE);
        const xiaotai_cloud_service_rtc_event ev = {.generation = generation, .state = XIAOTAI_CLOUD_SERVICE_RTC_CONNECTED};
        assert(xiaotai_live_feed_rtc_event(&ev) == XIAOTAI_OK);
    }
    g_media.down = config->down_video;
    g_media.prepared = config->video;
    g_media.last_profile = profile;
    g_media.last_decode_audio = config->decode_audio;
    g_media.last_playback = config->playback;
    ++g_media.prepare_calls;
    if (pause_at == CALL_PREPARE) {
        assert(g_cloud.rtc_sub_audio_calls == 1 && g_cloud.last_cmd_word == XIAOTAI_CLOUD_SERVICE_RTC_CONFIRM_CALL);
        pause_view(CALL_PREPARE);
    }
    pause_view(VIEW_PREPARE);
    if (g_media.enforce_monotonic_media_gen) {
        if (generation == 0U || generation <= g_media.highest_media_gen) {
            return XIAOTAI_MEDIA_STATE;
        }
        g_media.highest_media_gen = generation;
    }
    g_media.last_gen = generation;
    return g_media.prepare_status;
}

static xiaotai_media_status_t fm_start(uint64_t generation)
{
    if (g_media.check_view) {
        assert(snap_now().view.state == XIAOTAI_UI_SESSION_CONNECTING && generation == g_media.last_gen);
        assert(g_media.prepare_calls == g_media.start_calls + 1);
    }
    if (g_media.revoke_in_start) {
        const xiaotai_lease_request_t call = {
            .name = "call",
            .generation = 1U,
            .resources = XIAOTAI_RESOURCE_LINK,
            .may_preempt = true,
            .deadline_us = xiaotai_time_us() + 3000000LL,
        };
        xiaotai_lease_key_t key = {0};
        assert(xiaotai_lease_request(&call, &key) == XIAOTAI_OK);
        assert(g_media.stop_calls == 0); /* STARTING cannot be stopped until start returns. */
        xiaotai_lease_snapshot_t lsnap = {0};
        if (xiaotai_lease_snapshot(key, &lsnap) == XIAOTAI_OK) {
            if (lsnap.pending != 0U) assert(xiaotai_lease_cancel(key) == XIAOTAI_OK);
            else if (lsnap.held != 0U) assert(xiaotai_lease_confirm_return(key, lsnap.held) == XIAOTAI_OK);
        }
    }
    ++g_media.start_calls;
    pause_view(VIEW_MEDIA);
    g_media.last_gen = generation;
    if (g_media.start_delay_ms > 0U) {
        xiaotai_delay_ms(g_media.start_delay_ms);
    }
    return g_media.start_status;
}

static uint64_t flushed_gen;
static unsigned flush_calls;

static xiaotai_media_status_t fm_flush_playback(uint64_t generation)
{
    ++flush_calls;
    flushed_gen = generation;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_set_capture(uint64_t generation, bool transmit)
{
    (void)generation;
    ++g_media.capture_calls;
    g_media.last_transmit = transmit;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_request_key(uint64_t generation)
{
    (void)generation;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_set_output(unsigned percent, bool muted)
{
    g_media.volume = percent > 100U ? 100U : percent;
    g_media.muted = muted;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_get_output(unsigned *percent, bool *muted)
{
    if (percent) *percent = g_media.volume;
    if (muted) *muted = g_media.muted;
    return XIAOTAI_MEDIA_OK;
}

static xiaotai_media_status_t fm_stop(uint64_t generation, uint32_t drain_ms)
{
    (void)generation;
    (void)drain_ms;
    assert(!mixed_into);
    vt_push(VT_MEDIA_STOP);
    ++g_media.stop_calls;
    return g_media.stop_status;
}

static xiaotai_video_mode_t fm_preferred(void) { return g_media.preferred; }

static const xiaotai_live_media_ops_t k_fake_media_ops = {
    .prompt_start = fm_prompt,
    .prompt_cancel = fm_cancel,
    .mix_start = fm_mix,
    .mix_cancel = fm_unmix,
    .get_preferred_video_mode = fm_preferred,
    .prepare_profile = fm_prepare,
    .start = fm_start,
    .set_capture = fm_set_capture,
    .flush_playback = fm_flush_playback,
    .request_key = fm_request_key,
    .set_output = fm_set_output,
    .get_output = fm_get_output,
    .stop = fm_stop,
};
