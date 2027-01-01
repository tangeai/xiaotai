// SPDX-License-Identifier: MIT
#pragma once
/* Private business state, diagnostics and test hooks. */
#include "../include/xiaotai/live_provider.h"
#include "xiaotai/live_business.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool online;
    uint8_t setup_state; /* xiaotai_ui_setup_state_t */
    char setup_name[33];
    char setup_address[XIAOTAI_UI_SETUP_ADDRESS_MAX];
} xiaotai_live_net_snapshot_t;

typedef xiaotai_err_t (*xiaotai_live_net_snapshot_fn)(xiaotai_live_net_snapshot_t *out, void *ctx);
typedef xiaotai_err_t (*xiaotai_live_pump_start_fn)(uint64_t generation, bool video, void *ctx);
typedef xiaotai_err_t (*xiaotai_live_pump_stop_fn)(uint64_t generation, void *ctx);

/* Injected network snapshot and per-generation frame pump callbacks. */
typedef struct {
    xiaotai_live_net_snapshot_fn net_snapshot;
    void *net_ctx;
    xiaotai_live_pump_start_fn pump_start;
    xiaotai_live_pump_stop_fn pump_stop;
    void *pump_ctx;
} xiaotai_live_assembly_hooks_t;

/* Diagnostics for #144 rollback error retention and arbitration counters. */
typedef struct {
    uint64_t last_media_failed_generation;
    xiaotai_media_status_t original_media_status;
    xiaotai_media_status_t cleanup_media_status;
    xiaotai_err_t cleanup_cloud_err;
    xiaotai_err_t cleanup_pump_err;
    uint32_t media_failures;
    uint32_t cleanup_errors;
    uint32_t stale_events_discarded;
    uint32_t duplicate_rings_ignored;
    uint32_t handovers_requested;
    uint32_t handovers_completed;
    uint32_t pump_starts;
    uint32_t pump_stops;
} xiaotai_live_diagnostics_t;

void live_copy_utf8(char *dst, size_t cap, const char *src);
void xiaotai_live_set_assembly(const xiaotai_live_assembly_hooks_t *hooks);
xiaotai_err_t xiaotai_live_set_book(const xiaotai_cloud_service_contact *items, size_t count,
                                    const xiaotai_cloud_service_contact_stats *stats);

static inline bool live_video_duplex(uint16_t mask, unsigned up, unsigned down)
{
    return (mask & xiaotai_video_duplex_bit(up, down)) != 0U;
}

/* Never infer concurrent support from two independent directions, and never
 * select downlink video on a headless board without a display screen. */
static inline void live_video_pair(xiaotai_media_video_capabilities_t caps, bool duplex,
                                   uint8_t *up, uint8_t *down)
{
    *up = *down = 0;
    const bool has_screen = caps.screen_width != 0U && caps.screen_height != 0U;
    const uint8_t order[] = {XIAOTAI_VIDEO_H264, XIAOTAI_VIDEO_MJPEG};
    for (unsigned ui = 0U; ui < 2U; ++ui) {
        const unsigned u = order[ui];
        if (!(caps.up_mask & (1U << u))) continue;
        if (!*up) *up = (uint8_t)u;
        if (!duplex || !has_screen) return;
        for (unsigned vi = 0U; vi < 2U; ++vi) {
            const unsigned v = order[vi];
            if ((caps.down_mask & (1U << v)) && live_video_duplex(caps.duplex_mask, u, v)) {
                *up = (uint8_t)u;
                *down = (uint8_t)v;
                return;
            }
        }
    }
}

static inline uint8_t live_preferred_codec(uint8_t mask)
{
    if (mask & (1U << XIAOTAI_VIDEO_H265)) return XIAOTAI_VIDEO_H265;
    if (mask & (1U << XIAOTAI_VIDEO_H264)) return XIAOTAI_VIDEO_H264;
    if (mask & (1U << XIAOTAI_VIDEO_MJPEG)) return XIAOTAI_VIDEO_MJPEG;
    return XIAOTAI_VIDEO_OFF;
}

static inline uint8_t live_profile_video(uint8_t mode)
{
    if (mode == XIAOTAI_VIDEO_H265) return XIAOTAI_CLOUD_SERVICE_CODEC_H265;
    if (mode == XIAOTAI_VIDEO_H264) return XIAOTAI_CLOUD_SERVICE_CODEC_H264;
    if (mode == XIAOTAI_VIDEO_MJPEG) return XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
    return XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
}

enum {
    LIVE_H264_MASK = 1U << XIAOTAI_VIDEO_H264,
    LIVE_MJPEG_MASK = 1U << XIAOTAI_VIDEO_MJPEG,
    LIVE_H265_MASK = 1U << XIAOTAI_VIDEO_H265,
    LIVE_VIDEO_MASK = LIVE_H265_MASK | LIVE_H264_MASK | LIVE_MJPEG_MASK,
};

/* Cloud bits start at H264, while media reserves bit zero for OFF. */
_Static_assert(LIVE_H264_MASK == (XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H264 << 1) &&
               LIVE_MJPEG_MASK == (XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_MJPEG << 1) &&
               LIVE_H265_MASK == (XIAOTAI_CLOUD_SERVICE_VIDEO_BIT_H265 << 1), "video mask mapping");

static inline unsigned live_video_count(uint8_t mask)
{
    return !!(mask & LIVE_H265_MASK) + !!(mask & LIVE_H264_MASK) + !!(mask & LIVE_MJPEG_MASK);
}

static inline unsigned live_video_priority(uint8_t mask)
{
    return (mask & LIVE_H265_MASK ? 4U : 0U) | (mask & LIVE_H264_MASK ? 2U : 0U) |
           (mask & LIVE_MJPEG_MASK ? 1U : 0U);
}

/* For each of at most eight uplink subsets, keep every decoder compatible
 * with ALL its encoders. A smaller downlink set cannot improve the score. */
static inline void live_call_profile_masks(xiaotai_media_video_capabilities_t caps, uint8_t *up, uint8_t *down)
{
    const unsigned send = caps.up_mask & LIVE_VIDEO_MASK;
    const unsigned receive = caps.screen_width && caps.screen_height ? caps.down_mask & LIVE_VIDEO_MASK : 0;
    unsigned best = 0;
    *up = *down = 0;
    for (unsigned u = send; ; u = (u - 1U) & send) {
        unsigned d = receive;
        for (unsigned i = 1; i <= XIAOTAI_VIDEO_H265; ++i) {
            if (!(u & (1U << i))) continue;
            for (unsigned j = 1; j <= XIAOTAI_VIDEO_H265; ++j)
                if (!live_video_duplex(caps.duplex_mask, i, j)) d &= ~(1U << j);
        }
        /* Lexicographic order: duplex, total breadth, uplink, downlink. */
        const unsigned score = ((u && d) << 9) | ((live_video_count(u) + live_video_count(d)) << 6) |
                               (live_video_priority(u) << 3) | live_video_priority(d);
        if (score > best) {
            best = score;
            *up = (uint8_t)u;
            *down = (uint8_t)d;
        }
        if (!u) break;
    }
}

static inline uint8_t live_profile_video_mask(uint8_t mask)
{
    mask &= LIVE_VIDEO_MASK;
    if (mask & (mask - 1U)) return XIAOTAI_CLOUD_SERVICE_VIDEO_SET(mask >> 1);
    return live_profile_video(live_preferred_codec(mask));
}

/* VoIP advertises one codec per direction. */
static inline void live_call_profile(xiaotai_media_video_capabilities_t caps, uint8_t *up, uint8_t *down)
{
    live_video_pair(caps, true, up, down);
    if (!*up && caps.screen_width && caps.screen_height) {
        *down = live_preferred_codec(caps.down_mask & (LIVE_H264_MASK | LIVE_MJPEG_MASK));
    }
}

xiaotai_err_t xiaotai_live_set_contacts(const xiaotai_cloud_service_contact *items, size_t count);
xiaotai_err_t xiaotai_live_set_wechat_entries(const xiaotai_cloud_service_wechat_entry *entries, size_t count);
xiaotai_err_t xiaotai_live_set_setup(uint8_t state, const char *ap_name, const char *address);
xiaotai_err_t xiaotai_live_set_settings(const xiaotai_ui_settings_view_t *settings);
xiaotai_err_t xiaotai_live_set_ai_caption(const char *text, const char *emotion);
xiaotai_err_t xiaotai_live_set_ai_state(uint8_t phase, uint8_t speaker, uint8_t level,
                                        uint32_t duration_ms, bool bump_caption_seq);
xiaotai_err_t xiaotai_live_set_room_metrics(uint64_t room_generation, uint16_t members, const char *talker,
                                            uint32_t up, uint32_t down, uint32_t signal);
bool xiaotai_live_net_connected(void);
xiaotai_err_t xiaotai_live_complete_handover(uint64_t generation, xiaotai_err_t result);
void xiaotai_live_set_handover_defer(bool defer);
void xiaotai_live_set_ai_connect_timeout_ms(uint32_t timeout_ms);
void xiaotai_live_set_ai_handshake_timeout_ms(uint32_t timeout_ms);
void xiaotai_live_get_diagnostics(xiaotai_live_diagnostics_t *out);

/* Internal diagnostics helpers (implemented in live_diagnostics.c). */
void live_diag_reset(void);
void live_diag_record_media_failure(uint64_t generation, xiaotai_media_status_t original,
                                    xiaotai_media_status_t cleanup_media, xiaotai_err_t cleanup_cloud,
                                    xiaotai_err_t cleanup_pump);
void live_diag_count_stale(void);
void live_diag_count_dup_ring(void);
void live_diag_count_handover_req(void);
void live_diag_count_handover_done(void);
void live_diag_count_pump_start(void);
void live_diag_count_pump_stop(void);
void live_diag_snapshot(xiaotai_live_diagnostics_t *out);

#ifdef __cplusplus
}
#endif
