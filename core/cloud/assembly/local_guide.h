// SPDX-License-Identifier: MIT
#pragma once
/* Owner only. The request hook queues work without waiting on media.
 * The separate prompt_cancel fence runs before another output takes over. */
#include "ap_guide_data.h"

enum { GUIDE_ASSET = 779 };
static struct {
    uint64_t last, admitted, requested, borrowed, playing;
    uint32_t timer, retry_ms;
} guide;

static void guide_step(void *ctx);

static bool guide_poll(void)
{
    const uint32_t delay = guide.retry_ms ? guide.retry_ms : 100;
    if (!xiaotai_timer_start(delay, guide_step, NULL, &guide.timer)) return true;
    if (delay == 100) XIAOTAI_LOGW(TAG, "AP guide retirement timer unavailable");
    return false;
}

/* Erasing slot zero discards ANY dynamic asset. Only do so while the
 * guide still owns the slot. Retain ownership on a failed erase. */
static xiaotai_media_status_t guide_preempt(void)
{
    guide.requested = 0;
    if (guide.timer && xiaotai_on_owner()) xiaotai_timer_cancel(guide.timer);
    guide.timer = 0;
    if (!guide.borrowed) return XIAOTAI_MEDIA_OK;
    if (guide.playing) {
        const xiaotai_media_status_t cancel = xiaotai_media_prompt_cancel(guide.playing);
        if (!cancel) guide.playing = 0;
        else if (!guide.retry_ms) XIAOTAI_LOGW(TAG, "AP guide cancel (%d)", (int)cancel);
    }
    const xiaotai_media_status_t rc = xiaotai_media_load_prompt(0, NULL, 0);
    if (!rc) {
        guide.borrowed = guide.playing = 0;
        guide.retry_ms = 0;
    } else {
        /* Warn once per failed handoff and back off background erasure.
         * Explicit preemption still tries immediately. */
        if (!guide.retry_ms) XIAOTAI_LOGW(TAG, "AP guide erase (%d)", (int)rc);
        if (guide.retry_ms < 1600) guide.retry_ms = guide.retry_ms ? guide.retry_ms * 2 : 100;
        if (xiaotai_on_owner()) guide_poll();
    }
    return rc;
}

static xiaotai_media_status_t guide_cancel_media(uint64_t id)
{
    /* A failed or naturally completed guide must not cancel a later tone. */
    if (id && id == guide.admitted) return guide_preempt();
    return xiaotai_media_prompt_cancel(id);
}

static void guide_step(void *ctx)
{
    (void)ctx;
    guide.timer = 0;
    const uint64_t id = guide.requested;
    if (!id) {
        (void)guide_preempt();
        return;
    }
    if (guide.playing) {
        /* The idle player has no completion callback. Erase returns BUSY
         * while the worker borrows the WAV and succeeds after it exits. */
        const xiaotai_media_status_t rc = xiaotai_media_load_prompt(0, NULL, 0);
        if (!rc) guide.borrowed = guide.playing = guide.requested = 0;
        else if (rc != XIAOTAI_MEDIA_BUSY || !guide_poll()) (void)guide_preempt();
        return;
    }

    const xiaotai_binding_policy_t *policy = &g_xiaotai_product_policy.binding;
    unsigned minimum = policy->has_headless_min_volume_pct ? policy->headless_min_volume_pct :
                       XIAOTAI_DEFAULT_HEADLESS_MIN_VOLUME_PCT;
    if (minimum > 100) minimum = 100;
    /* effective_gain applies the temporary floor even for muted output.
     * Never alter the user's saved or current global settings. */
    guide.requested = 0;
    if (!minimum) {
        unsigned volume;
        bool muted;
        if (xiaotai_media_get_output(&volume, &muted) || muted || !volume) return;
    }
    xiaotai_media_status_t rc = xiaotai_media_load_prompt(GUIDE_ASSET, ap_guide_data, sizeof ap_guide_data);
    if (!rc) {
        const xiaotai_media_prompt_options_t once = {.repeat_count = 1, .min_volume_pct = (uint8_t)minimum};
        rc = xiaotai_media_prompt_start(id, GUIDE_ASSET, &once);
        guide.borrowed = id;
        if (rc) (void)guide_preempt();
    }
    if (rc) {
        XIAOTAI_LOGW(TAG, "AP guide unavailable (%d)", (int)rc);
        return;
    }
    guide.playing = guide.requested = id;
    if (!guide_poll()) (void)guide_preempt();
}

static xiaotai_err_t guide_request(uint8_t action, uint64_t id, void *ctx)
{
    (void)ctx;
    if (!id) return XIAOTAI_ERR_INVALID_ARG;
    if (action == XIAOTAI_LIVE_GUIDE_CANCEL) {
        if (id == guide.requested) guide.requested = 0;
        return XIAOTAI_OK;
    }
    if (action == XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (action != XIAOTAI_LIVE_GUIDE_AP_PROVISIONING) return XIAOTAI_ERR_INVALID_ARG;
    if (id <= guide.last) return XIAOTAI_ERR_INVALID_STATE;
    guide.last = id;
    if (guide.requested || guide.borrowed || s_voice_prompt) return XIAOTAI_ERR_BUSY;
    const xiaotai_err_t err = xiaotai_timer_start(0, guide_step, NULL, &guide.timer);
    if (!err) guide.admitted = guide.requested = id;
    return err;
}

static bool guide_binding_load(const uint8_t *wav, size_t bytes)
{
    return !guide_preempt() && bind_voice_load(wav, bytes);
}

static xiaotai_media_status_t guide_ring(uint64_t generation, uint32_t asset,
                                         const xiaotai_media_prompt_options_t *options)
{
    const xiaotai_media_status_t rc = guide_preempt();
    return rc ? rc : xiaotai_media_prompt_start(generation, asset, options);
}

static xiaotai_media_status_t guide_prepare(uint64_t gen, const xiaotai_media_config_t *cfg,
                                           xiaotai_playback_policy_t policy, xiaotai_h264_profile_t profile)
{
    const xiaotai_media_status_t rc = guide_preempt();
    return rc ? rc : xiaotai_media_prepare_profile(gen, cfg, policy, profile);
}

#if defined(XIAOTAI_LIVE_PACKET_AUDIO) && XIAOTAI_LIVE_PACKET_AUDIO
static xiaotai_media_status_t guide_audio(uint64_t gen, const xiaotai_media_config_t *cfg,
                                         xiaotai_playback_policy_t policy, xiaotai_h264_profile_t profile,
                                         xiaotai_media_audio_pair_t pair)
{
    const xiaotai_media_status_t rc = guide_preempt();
    return rc ? rc : xiaotai_media_prepare_audio_profile(gen, cfg, policy, profile, pair);
}
#endif
