// SPDX-License-Identifier: MIT
#pragma once
#include "live_screen.h"
#include "xiaotai/port/os.h"

static inline xiaotai_err_t panel_live_post_action(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted)
{
    const xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof req,
        .action = (uint8_t)action,
        .muted = muted,
        .value = value,
        .generation = generation,
    };
    return xiaotai_ui_post(&req);
}

static inline uint32_t panel_live_monotonic_now_ms(void)
{
    const int64_t us = xiaotai_time_us();
    return us > 0 ? (uint32_t)((uint64_t)us / 1000U) : 0U;
}

#if defined(__GNUC__) || defined(__clang__)
#define PANEL_PRIVATE __attribute__((visibility("hidden")))
#else
#define PANEL_PRIVATE
#endif

static inline void panel_live_wipe_bytes(void *p, size_t n)
{
    volatile unsigned char *b = (volatile unsigned char *)p;
    if (!b) return;
    while (n--) *b++ = 0U;
}

static inline xiaotai_err_t panel_live_check_geometry(uint16_t width, uint16_t height, bool dual_eyes)
{
    if (width < 61U || height < 64U) return XIAOTAI_ERR_INVALID_ARG;
#if defined(XIAOTAI_DUAL_EYES) && XIAOTAI_DUAL_EYES
    dual_eyes = true;
#endif
    if (width > 128U || height > 64U || dual_eyes) return XIAOTAI_ERR_NOT_SUPPORTED;
    return XIAOTAI_OK;
}

PANEL_PRIVATE xiaotai_live_screen_t *panel_live_app_screen(void);
PANEL_PRIVATE void panel_live_filter(xiaotai_ui_snapshot_t *snap);
PANEL_PRIVATE xiaotai_err_t panel_live_snapshot(xiaotai_ui_snapshot_t *snap);
PANEL_PRIVATE void panel_live_project(xiaotai_live_screen_t *screen, const xiaotai_ui_snapshot_t *snap,
                                      xiaotai_live_screen_view_t *view);
PANEL_PRIVATE bool panel_live_compact_text(const char *text);
PANEL_PRIVATE unsigned panel_live_text_columns(uint16_t width);
PANEL_PRIVATE unsigned panel_live_wrap_lines(const xiaotai_live_screen_t *s, xiaotai_live_screen_view_t *v,
                                            unsigned first, unsigned count, const char *text);
PANEL_PRIVATE const char *panel_live_bind_base_url(void);

PANEL_PRIVATE void panel_live_reset_keys(uint32_t declared_keys);
PANEL_PRIVATE void panel_live_foreground(bool foreground, xiaotai_live_screen_t *screen);
PANEL_PRIVATE xiaotai_err_t panel_live_key_edges(const xiaotai_live_screen_t *screen, uint32_t declared_keys,
                                                uint32_t keys, bool *acted);
PANEL_PRIVATE void panel_live_reset_ended(void);
#if PANEL_PHONE || XIAOTAI_FEATURE_AI_TALK
PANEL_PRIVATE xiaotai_err_t panel_live_end_by_user(uint8_t action, uint64_t generation, uint32_t key);
#endif
PANEL_PRIVATE uint32_t panel_live_drop_second_key(const xiaotai_ui_snapshot_t *snap, uint32_t keys);
#if XIAOTAI_FEATURE_ROOM
PANEL_PRIVATE void panel_live_retry_release(bool *acted);
#endif
