// SPDX-License-Identifier: MIT
#pragma once
/* Owner only. The request hook queues work without waiting on media.
 * The separate prompt_cancel fence runs before another output takes over. */
#if defined(XIAOTAI_LOCAL_AP_GUIDE) && XIAOTAI_LOCAL_AP_GUIDE
#include "ap_guide_data.h"
#endif
#if defined(XIAOTAI_LOCAL_WECHAT_GUIDE) && XIAOTAI_LOCAL_WECHAT_GUIDE
#include "wechat_guide_data.h"
#endif

enum { GUIDE_ASSET = 779 };
static struct {
    uint64_t last, admitted, requested, borrowed, playing, binding, retiring;
    bool headless;
    uint8_t action;
    const uint8_t *data;
    size_t bytes;
    uint32_t timer, retry_ms;
} guide;

static void guide_step(void *ctx);

static bool guide_poll(void)
{
    const uint32_t delay = guide.retry_ms ? guide.retry_ms : 100;
    if (!xiaotai_timer_start(delay, guide_step, NULL, &guide.timer)) return true;
    if (delay == 100) XIAOTAI_LOGW(TAG, "local guide retirement timer unavailable");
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
        else if (!guide.retry_ms) XIAOTAI_LOGW(TAG, "local guide cancel (%d)", (int)cancel);
    }
    const xiaotai_media_status_t rc = xiaotai_media_load_prompt(0, NULL, 0);
    if (!rc) {
        guide.borrowed = guide.playing = 0;
        guide.retry_ms = 0;
    } else {
        /* Warn once per failed handoff and back off background erasure.
         * Explicit preemption still tries immediately. */
        if (!guide.retry_ms) XIAOTAI_LOGW(TAG, "local guide erase (%d)", (int)rc);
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

static void guide_retire(void *ctx)
{
    (void)ctx;
    const uint64_t id = guide.retiring;
    guide.retiring = 0;
    if (id && !guide.requested && guide.playing == id) guide_preempt();
}

static xiaotai_err_t guide_output(void)
{
    if (s_voice_prompt) return XIAOTAI_ERR_BUSY;
    unsigned volume = 0;
    bool muted = true;
    if (xiaotai_media_get_output(&volume, &muted)) return XIAOTAI_ERR_BUSY;
    return muted || !volume ? XIAOTAI_ERR_NOT_ALLOWED : XIAOTAI_OK;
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
    if (guide.action == XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION) {
        xiaotai_ui_snapshot_t s = {.version = XIAOTAI_UI_CONTRACT_VERSION, .size = sizeof s};
        if (guide_output()) {
            guide_preempt();
            return;
        }
        const xiaotai_err_t snapshot = xiaotai_ui_snapshot(&s);
        if (snapshot == XIAOTAI_ERR_BUSY && !xiaotai_timer_start(10, guide_step, NULL, &guide.timer)) return;
        if (snapshot || !s.online || s.binding.state != XIAOTAI_UI_BOUND ||
            s.call.state || s.ai.state || s.room.state || s.view.state || s.wechat_count ||
            (guide.playing && s.binding.generation != guide.binding)) {
            guide_preempt();
            return;
        }
        guide.binding = s.binding.generation;
    }
    if (guide.playing) {
        /* The idle player has no completion callback. Erase returns BUSY
         * while the worker borrows the WAV and succeeds after it exits. */
        const xiaotai_media_status_t rc = xiaotai_media_load_prompt(0, NULL, 0);
        if (!rc) guide.borrowed = guide.playing = guide.requested = 0;
        else if (rc != XIAOTAI_MEDIA_BUSY || !guide_poll()) (void)guide_preempt();
        return;
    }

    unsigned minimum = 0;
    if (guide.action == XIAOTAI_LIVE_GUIDE_AP_PROVISIONING) {
        const xiaotai_binding_policy_t *policy = &g_xiaotai_product_policy.binding;
        minimum = policy->has_headless_min_volume_pct ? policy->headless_min_volume_pct :
                  XIAOTAI_DEFAULT_HEADLESS_MIN_VOLUME_PCT;
        if (minimum > 100) minimum = 100;
        if (!minimum && guide_output()) {
            guide_preempt();
            return;
        }
    }
    /* effective_gain applies the temporary floor even for muted output.
     * Never alter the user's saved or current global settings. */
    guide.requested = 0;
    xiaotai_media_status_t rc = xiaotai_media_load_prompt(GUIDE_ASSET, guide.data, guide.bytes);
    if (!rc) {
        const xiaotai_media_prompt_options_t once = {.repeat_count = 1, .min_volume_pct = (uint8_t)minimum};
        rc = xiaotai_media_prompt_start(id, GUIDE_ASSET, &once);
        guide.borrowed = id;
        if (rc) (void)guide_preempt();
    }
    if (rc) {
        XIAOTAI_LOGW(TAG, "local guide unavailable (%d)", (int)rc);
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
        if (id != guide.requested) return XIAOTAI_OK;
        guide.requested = 0;
        if (!guide.borrowed) {
            if (guide.timer) xiaotai_timer_cancel(guide.timer);
            guide.timer = 0;
        } else if (!guide.retiring && !xiaotai_run(guide_retire, NULL)) {
            guide.retiring = id;
        }
        return XIAOTAI_OK;
    }
    const uint8_t *data;
    size_t bytes;
    switch (action) {
    case XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION:
#if defined(XIAOTAI_LOCAL_WECHAT_GUIDE) && XIAOTAI_LOCAL_WECHAT_GUIDE
        if (!guide.headless) return XIAOTAI_ERR_NOT_SUPPORTED;
        data = wechat_guide_data;
        bytes = sizeof wechat_guide_data;
        break;
#else
        return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    case XIAOTAI_LIVE_GUIDE_AP_PROVISIONING:
#if defined(XIAOTAI_LOCAL_AP_GUIDE) && XIAOTAI_LOCAL_AP_GUIDE
        data = ap_guide_data;
        bytes = sizeof ap_guide_data;
        break;
#else
        return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    default:
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (id <= guide.last) return XIAOTAI_ERR_INVALID_STATE;
    guide.last = id;
    if (guide.requested || guide.borrowed || s_voice_prompt) return XIAOTAI_ERR_BUSY;
    const xiaotai_err_t err = xiaotai_timer_start(0, guide_step, NULL, &guide.timer);
    if (!err) {
        guide.action = action;
        guide.data = data;
        guide.bytes = bytes;
        guide.admitted = guide.requested = id;
    }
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
