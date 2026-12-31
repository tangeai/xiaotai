// SPDX-License-Identifier: MIT
/* Owner-only adapter. Use the same sequence as the call tones. Never join
 * the output worker or acquire the live lock inside the request hook. */
#pragma once
#include "wechat_guide_data.h"

enum { GUIDE_ASSET = 779 };
static struct {
    uint64_t last, admitted, requested, playing, binding, retiring;
    uint32_t timer;
} guide;

static void guide_step(void *ctx);

static void guide_disarm(void)
{
    if (guide.timer && xiaotai_on_owner()) xiaotai_timer_cancel(guide.timer);
    guide.timer = 0;
}

/* A load of 0 erases ANY dynamic asset. Only do it while we own this
 * exact borrow. A canceled timer cannot run again on the owner. */
static xiaotai_media_status_t guide_release(void)
{
    const uint64_t generation = guide.playing;
    if (!generation) return XIAOTAI_MEDIA_OK;
    xiaotai_media_status_t rc = xiaotai_media_prompt_cancel(generation);
    if (rc) XIAOTAI_LOGW(TAG, "guide cancel (%d)", (int)rc);
    rc = xiaotai_media_load_prompt(0, NULL, 0);
    if (rc) XIAOTAI_LOGW(TAG, "guide erase (%d)", (int)rc);
    else guide.playing = 0;
    return rc;
}

/* A higher priority output can arrive before the deferred retirement.
 * Complete the media fence before handing it the output or the slot. */
static xiaotai_media_status_t guide_preempt(void)
{
    guide_disarm();
    guide.requested = 0;
    xiaotai_media_status_t rc = guide_release();
    if (rc && xiaotai_on_owner()) (void)xiaotai_timer_start(100, guide_step, NULL, &guide.timer);
    return rc;
}

/* The owner calls media control after the nonblocking hook has returned.
 * Keep the admission ID through natural completion and failed starts. Such
 * IDs may never have reached the idle player. Other tones use its own fence. */
static xiaotai_media_status_t guide_cancel_media(uint64_t id)
{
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
    if (guide.playing && guide.playing != id && guide_release()) {
        guide.requested = 0;
        (void)xiaotai_timer_start(100, guide_step, NULL, &guide.timer);
        return;
    }
    if (!id) return;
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
    if (guide.playing) {
        /* The idle API has no completion callback. Its erase is BUSY
         * throughout the borrow, then frees our copy on completion or IO. */
        xiaotai_media_status_t rc = xiaotai_media_load_prompt(0, NULL, 0);
        if (rc == XIAOTAI_MEDIA_BUSY && !xiaotai_timer_start(100, guide_step, NULL, &guide.timer)) return;
        if (rc) {
            XIAOTAI_LOGW(TAG, "guide retirement (%d)", (int)rc);
            guide_preempt();
        } else {
            guide.playing = guide.requested = 0;
        }
        return;
    }

    guide.requested = 0;
    guide.binding = s.binding.generation;
    xiaotai_media_status_t rc = xiaotai_media_load_prompt(GUIDE_ASSET, wechat_guide_data, sizeof wechat_guide_data);
    if (!rc) {
        const xiaotai_media_prompt_options_t once = {.repeat_count = 1, .gap_ms = 0, .min_volume_pct = 0};
        rc = xiaotai_media_prompt_start(id, GUIDE_ASSET, &once);
        if (rc) (void)xiaotai_media_load_prompt(0, NULL, 0);
    }
    if (rc) {
        XIAOTAI_LOGW(TAG, "guide unavailable (%d)", (int)rc);
        return;
    }
    guide.playing = guide.requested = id;
    if (xiaotai_timer_start(100, guide_step, NULL, &guide.timer)) guide_preempt();
}

static xiaotai_err_t guide_request(uint8_t action, uint64_t id, void *ctx)
{
    (void)ctx;
    if (!id) return XIAOTAI_ERR_INVALID_ARG;
    if (action == XIAOTAI_LIVE_GUIDE_CANCEL) {
        if (guide.requested != id) return XIAOTAI_OK;
        guide.requested = 0;
        /* Keep the existing timer as fallback if the owner queue is full.
         * Never wait on a media lock or on a device write in this hook. */
        if (!guide.playing) guide_disarm();
        else if (!guide.retiring && !xiaotai_run(guide_retire, NULL)) guide.retiring = id;
        return XIAOTAI_OK;
    }
    if (action != XIAOTAI_LIVE_GUIDE_WECHAT_AUTHORIZATION) return XIAOTAI_ERR_INVALID_ARG;
    if (id <= guide.last) return XIAOTAI_ERR_INVALID_STATE;
    guide.last = id;
    if (guide.requested || s_voice_prompt) return XIAOTAI_ERR_BUSY;
    uint32_t next = 0;
    const xiaotai_err_t err = xiaotai_timer_start(0, guide_step, NULL, &next);
    if (!err) {
        guide_disarm();
        guide.timer = next;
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
