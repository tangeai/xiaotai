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

static inline bool live_peer_supports_codec(uint8_t codec, uint8_t mode)
{
    return mode && (codec == live_profile_video(mode) ||
                    codec == XIAOTAI_CLOUD_SERVICE_CODEC_H264_THEN_MJPEG ||
                    codec == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG_THEN_H264);
}

/* Match only codecs in the published local profile. A signal may narrow
 * either direction but cannot grant a stream absent from the offer. */
static inline live_call_video_t live_match_video_locked(xiaotai_cloud_service_peer_video peer, uint8_t dir)
{
#if XIAOTAI_FEATURE_VIDEO_CALL
    live_call_video_t pair;
    live_call_profile(g_live.caps, &pair.up, &pair.down);
    if ((dir != XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY && dir != XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV) ||
        !live_peer_supports_codec(peer.down_video, pair.up)) pair.up = 0;
    if ((dir != XIAOTAI_CLOUD_SERVICE_VOIP_RECVONLY && dir != XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV) ||
        !live_peer_supports_codec(peer.up_video, pair.down)) pair.down = 0;
    return pair;
#else
    (void)peer;
    (void)dir;
    return (live_call_video_t){0};
#endif
}

static inline live_call_video_t live_incoming_voip_video_locked(const xiaotai_cloud_service_voip_signal *sig)
{
    if (!sig->video) return (live_call_video_t){0};
    xiaotai_cloud_service_peer_video peer = sig->peer_video;
    /* Gateway codecs describe the local directions. Normalize them once and
     * never fill a gap in an explicit peer offer with a bridge direction. */
    if (!peer.up_video && !peer.down_video) {
        if (sig->bridge_up == XIAOTAI_CLOUD_SERVICE_CODEC_H264 || sig->bridge_up == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG)
            peer.down_video = sig->bridge_up;
        if (sig->bridge_down == XIAOTAI_CLOUD_SERVICE_CODEC_MJPEG) peer.up_video = sig->bridge_down;
    }
    return live_match_video_locked(peer, sig->video_dir);
}

static inline live_call_video_t live_dial_video_locked(uint8_t action, uint16_t index)
{
    const bool wx = action == XIAOTAI_UI_WECHAT_VIDEO_DIAL;
    if (!wx && action != XIAOTAI_UI_VIDEO_DIAL && action != XIAOTAI_UI_DEVICE_VIDEO_SENDONLY &&
        action != XIAOTAI_UI_DEVICE_VIDEO_SENDRECV) return (live_call_video_t){0};
    if (wx && index >= g_live.wechat_entry_count) return (live_call_video_t){0};
    return live_match_video_locked(wx ? g_live.wechats[index].peer_video : g_live.devices[index].peer_video,
        action == XIAOTAI_UI_DEVICE_VIDEO_SENDONLY ? XIAOTAI_CLOUD_SERVICE_VOIP_SENDONLY
                                                    : XIAOTAI_CLOUD_SERVICE_VOIP_SENDRECV);
}
