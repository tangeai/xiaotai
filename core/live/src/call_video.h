// SPDX-License-Identifier: MIT
#pragma once
#include "../feature_defaults.h"
#include "live_state.h"

typedef struct {
    uint8_t up, down;
} live_call_video_t;

static inline uint8_t live_video_direction(live_call_video_t pair)
{
    if (pair.up) return pair.down ? XIAOTAI_UI_CALL_VIDEO_SENDRECV : XIAOTAI_UI_CALL_VIDEO_SENDONLY;
    return pair.down ? XIAOTAI_UI_CALL_VIDEO_RECVONLY : XIAOTAI_UI_CALL_VIDEO_NONE;
}

static inline uint8_t live_voip_direction(live_call_video_t pair)
{
    if (pair.up) return pair.down ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV : XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY;
    return pair.down ? XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY : XIAOTAI_CLOUD_SERVICE_VOIP_AUDIO;
}

static inline void live_agree_video_locked(live_call_video_t pair)
{
    g_live.call.video_mode = pair.up;
    g_live.call.down = pair.down;
    g_live.call.orig_video_dir = live_video_direction(pair);
    live_view_agree_video_locked(g_live.call.orig_video_dir);
}

static inline uint8_t live_peer_video_mask(uint8_t codec)
{
    if (codec == XIAOTAI_CLOUD_SERVICE_CODEC_H264) return LIVE_H264_MASK;
    if (codec == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG) return LIVE_MJPEG_MASK;
    if (codec == XIAOTAI_CLOUD_SERVICE_CODEC_H264_THEN_MJPEG ||
        codec == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG_THEN_H264) return LIVE_VIDEO_MASK;
    return 0;
}

static inline void live_published_video_locked(bool wechat, uint8_t *up, uint8_t *down)
{
    if (!wechat) {
        live_call_profile_masks(g_live.caps, up, down);
        return;
    }
    live_call_profile(g_live.caps, up, down);
    if (*up) *up = 1U << *up;
    if (*down) *down = 1U << *down;
}

/* Match only codecs in the published local profile. A signal may narrow
 * either direction but cannot grant a stream absent from the offer. */
static inline live_call_video_t live_match_video_locked(xiaotai_cloud_service_peer_video peer, uint8_t dir, bool wechat)
{
#if XIAOTAI_FEATURE_VIDEO_CALL
    uint8_t up, down;
    live_published_video_locked(wechat, &up, &down);
    live_call_video_t pair = {0};
    if (dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY || dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV)
        pair.up = live_preferred_codec(up & live_peer_video_mask(peer.down_video));
    if (dir == XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY || dir == XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV)
        pair.down = live_preferred_codec(down & live_peer_video_mask(peer.up_video));
    return pair;
#else
    (void)peer;
    (void)dir;
    (void)wechat;
    return (live_call_video_t){0};
#endif
}

static inline xiaotai_cloud_service_peer_video live_voip_peer_video(xiaotai_cloud_service_peer_video peer,
                                                                    uint8_t bridge_up, uint8_t bridge_down)
{
    /* Gateway codecs describe the local directions. Normalize them once and
     * never fill a gap in an explicit peer offer with a bridge direction. */
    if (!peer.up_video && !peer.down_video) {
        if (bridge_up == XIAOTAI_CLOUD_SERVICE_CODEC_H264 || bridge_up == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG)
            peer.down_video = bridge_up;
        if (bridge_down == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG) peer.up_video = bridge_down;
    }
    return peer;
}

static inline live_call_video_t live_incoming_voip_video_locked(const xiaotai_cloud_service_voip_signal *sig)
{
    if (!sig->video) return (live_call_video_t){0};
    return live_match_video_locked(live_voip_peer_video(sig->peer_video, sig->bridge_up, sig->bridge_down),
                                   sig->video_dir, true);
}

static inline live_call_video_t live_dial_video_locked(uint8_t action, uint16_t index)
{
    const bool wx = action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    if (!wx && action != XIAOTAI_UI_VIDEO_DIAL && action != XIAOTAI_UI_DEVICE_VIDEO_SENDONLY &&
        action != XIAOTAI_UI_DEVICE_VIDEO_SENDRECV) return (live_call_video_t){0};
    if (wx) {
        if (index >= g_live.wechat_entry_count) return (live_call_video_t){0};
        const live_wechat_entry_t *entry = &g_live.wechats[index];
        return live_match_video_locked(live_voip_peer_video(entry->peer_video, entry->bridge_up, entry->bridge_down),
                                       XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV, true);
    }
    return live_match_video_locked(g_live.devices[index].peer_video,
        action == XIAOTAI_UI_DEVICE_VIDEO_SENDONLY ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY
                                                    : XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV, false);
}
