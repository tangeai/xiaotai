// SPDX-License-Identifier: MIT
#pragma once
#include "tiRTC.h"

enum { TGTRP_VIDEO_SEND_EVENT_REASON_RECEIVER_BWE = 3,
       TGTRP_VIDEO_SEND_EVENT_REASON_RECEIVER_BWE_RECOVERY = 4 };
typedef struct {
    uint32_t struct_size, event_seq;
    uint8_t event_type, reason, stream_id;
    uint32_t rtt_ms, pending_head_wait_ms, unacked_segments, pending_frames, dropped_pending_frames;
    uint32_t target_bitrate_bps, receive_bitrate_bps, loss_rate_ppm;
    uint8_t bwe_state;
} tgtrp_video_send_event_t;
typedef void (*TIRTCVIDEOSENDMONITOR)(const tgtrp_video_send_event_t *, void *);
int TiRtcSetVideoSendMonitor(tirtc_conn_t, uint8_t, TIRTCVIDEOSENDMONITOR, void *);
