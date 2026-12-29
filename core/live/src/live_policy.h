// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/product_policy.h"

#if defined(__has_include)
#if __has_include("xiaotai_selected_policy.h")
#include "xiaotai_selected_policy.h"
#define HAS_GENERATED_POLICY 1
#endif
#endif

#ifndef HAS_GENERATED_POLICY
/* Standalone builds have no generated product or extra link dependencies. */
static const xiaotai_product_policy_t g_xiaotai_product_policy = {0};
#endif

static inline bool live_audio_fallback(void)
{
    return g_xiaotai_product_policy.call_policy.video_mismatch == XIAOTAI_VIDEO_MISMATCH_FALLBACK_AUDIO;
}
