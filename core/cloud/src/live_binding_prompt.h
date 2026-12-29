// SPDX-License-Identifier: MIT
#pragma once
/* Production assembly adapter. The binding controller itself can also be
 * built without a media pipeline. */
#include "cloud_policy.h"
#include "xiaotai/media_control.h"
#include "xiaotai/port/log.h"

/* The single replaceable prompt slot is borrowed only during binding. */
#define BIND_VOICE_ASSET 778U

static bool bind_voice_load(const uint8_t *wav, size_t bytes)
{
    const xiaotai_media_status_t rc = xiaotai_media_load_prompt(BIND_VOICE_ASSET, wav, bytes);
    if (rc) XIAOTAI_LOGW("binding", "binding prompt load failed (%d)", (int)rc);
    return rc == XIAOTAI_MEDIA_OK;
}

static void bind_voice_stop(uint64_t generation)
{
    if (generation) (void)xiaotai_media_prompt_cancel(generation);
    const xiaotai_media_status_t rc = xiaotai_media_load_prompt(0, NULL, 0);
    if (rc) XIAOTAI_LOGW("binding", "binding prompt erase failed (%d)", (int)rc);
}

static bool bind_voice_start(uint64_t generation, bool headless)
{
    const xiaotai_binding_policy_t *policy = &g_xiaotai_product_policy.binding;
    unsigned minimum = policy->has_headless_min_volume_pct ? policy->headless_min_volume_pct :
                       XIAOTAI_DEFAULT_HEADLESS_MIN_VOLUME_PCT;
    if (minimum > 100) minimum = 100;
    const xiaotai_media_prompt_options_t opts = {
        .repeat_count = 3, .gap_ms = 700,
        .min_volume_pct = headless ? (uint8_t)minimum : 0,
    };
    const xiaotai_media_status_t rc = xiaotai_media_prompt_start(generation, BIND_VOICE_ASSET, &opts);
    if (!rc) return true;
    XIAOTAI_LOGW("binding", "binding prompt start failed (%d)", (int)rc);
    bind_voice_stop(0);
    return false;
}
