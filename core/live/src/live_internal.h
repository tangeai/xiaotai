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

static inline bool live_video_duplex(uint8_t mask, unsigned up, unsigned down)
{
    return (mask & (1U << (2U * (up - 1U) + down - 1U))) != 0U;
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
    if (mask & (1U << XIAOTAI_VIDEO_H264)) return XIAOTAI_VIDEO_H264;
    if (mask & (1U << XIAOTAI_VIDEO_MJPEG)) return XIAOTAI_VIDEO_MJPEG;
    return XIAOTAI_VIDEO_OFF;
}

static inline uint8_t live_profile_video(uint8_t mode)
{
    if (mode == XIAOTAI_VIDEO_H264) return XIAOTAI_CLOUD_SERVICE_CODEC_H264;
    if (mode == XIAOTAI_VIDEO_MJPEG) return XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG;
    return XIAOTAI_CLOUD_SERVICE_CODEC_NONE;
}

enum {
    LIVE_H264_MASK = 1U << XIAOTAI_VIDEO_H264,
    LIVE_MJPEG_MASK = 1U << XIAOTAI_VIDEO_MJPEG,
    LIVE_VIDEO_MASK = LIVE_H264_MASK | LIVE_MJPEG_MASK,
};

/* The peer selects each direction independently. Publish only rectangles
 * whose entire Cartesian product is concurrent, widest first, then H.264. */
static inline void live_call_profile_masks(xiaotai_media_video_capabilities_t caps, uint8_t *up, uint8_t *down)
{
    enum { H = LIVE_H264_MASK, M = LIVE_MJPEG_MASK, BOTH = LIVE_VIDEO_MASK };
    static const struct { uint8_t up, down, pairs; } choices[] = {
        {BOTH, BOTH, 0x0f},
        {BOTH, H, 0x05}, {H, BOTH, 0x03}, {BOTH, M, 0x0a}, {M, BOTH, 0x0c},
        {H, H, 0x01}, {H, M, 0x02}, {M, H, 0x04}, {M, M, 0x08},
    };
    const uint8_t send = caps.up_mask & BOTH;
    const uint8_t receive = caps.screen_width && caps.screen_height ? caps.down_mask & BOTH : 0;
    for (unsigned i = 0; i < sizeof choices / sizeof *choices; ++i) {
        if ((send & choices[i].up) != choices[i].up || (receive & choices[i].down) != choices[i].down ||
            (caps.duplex_mask & choices[i].pairs) != choices[i].pairs) continue;
        *up = choices[i].up;
        *down = choices[i].down;
        return;
    }
    *up = send;
    *down = send ? 0 : receive;
}

static inline uint8_t live_profile_video_mask(uint8_t mask)
{
    if ((mask & LIVE_VIDEO_MASK) == LIVE_VIDEO_MASK) return XIAOTAI_CLOUD_SERVICE_CODEC_H264_THEN_MJPEG;
    return live_profile_video(live_preferred_codec(mask));
}

/* VoIP advertises one codec per direction. */
static inline void live_call_profile(xiaotai_media_video_capabilities_t caps, uint8_t *up, uint8_t *down)
{
    live_video_pair(caps, true, up, down);
    if (!*up && caps.screen_width && caps.screen_height) {
        *down = live_preferred_codec(caps.down_mask);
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
void live_diag_ai_interrupt(uint64_t rtc, const char *source, int64_t trigger, xiaotai_media_status_t status);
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
