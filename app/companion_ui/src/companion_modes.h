// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/ui_contract.h"
#include <stdbool.h>

/* Standalone host renderers exercise the full companion profile. */
#ifndef COMP_HAS_ROOM
#define COMP_HAS_ROOM 1
#endif
#ifndef COMP_HAS_LIVE_VIEW
#define COMP_HAS_LIVE_VIEW 1
#endif
#ifndef COMP_HAS_WECHAT
#define COMP_HAS_WECHAT 1
#endif
#ifndef COMP_HAS_VIDEO_CALL
#define COMP_HAS_VIDEO_CALL 1
#endif

static inline bool companion_sends(uint8_t dir)
{
    return dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY || dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV;
}

static inline bool companion_receives(uint8_t dir)
{
    return dir == XIAOTAI_UI_CALL_VIDEO_RECVONLY || dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV;
}

typedef enum {
    COMP_PRESENCE_UNKNOWN,
    COMP_PRESENCE_ONLINE,
    COMP_PRESENCE_OFFLINE,
} companion_presence_t;

static inline companion_presence_t companion_device_presence(const xiaotai_ui_contact_t *device)
{
    if (!device->online_known) return COMP_PRESENCE_UNKNOWN;
    return device->online ? COMP_PRESENCE_ONLINE : COMP_PRESENCE_OFFLINE;
}

/* Direction is the owner's intersection for this peer, never inferred from local hardware. */
static inline uint8_t companion_dial_action(uint64_t mask, bool wechat, companion_presence_t presence,
                                            bool video, uint8_t dir)
{
    /* Only a confirmed offline device blocks dialing. */
    if (!wechat && presence == COMP_PRESENCE_OFFLINE) return 0;
    if (wechat && !COMP_HAS_WECHAT) return 0;
    /* Camera-less displays can still receive one-way video. */
    if (video && !COMP_HAS_VIDEO_CALL && companion_sends(dir)) return 0;
    if (video && !companion_sends(dir) && !companion_receives(dir)) return 0;
    uint8_t action = wechat ? (video ? XIAOTAI_UI_WECHAT_VIDEO_DIAL : XIAOTAI_UI_WECHAT_AUDIO_DIAL)
                            : (video ? XIAOTAI_UI_VIDEO_DIAL : XIAOTAI_UI_DIAL);
    return mask & (UINT64_C(1) << action) ? action : 0;
}

static inline const char *companion_mode_label(uint8_t dir, bool video)
{
    switch (dir) {
    case XIAOTAI_UI_CALL_VIDEO_SENDONLY: return "单向视频（对方可见画面）";
    case XIAOTAI_UI_CALL_VIDEO_RECVONLY: return "单向视频（仅看对方画面）";
    case XIAOTAI_UI_CALL_VIDEO_SENDRECV: return "双向视频";
    default: return video ? "视频方向待确认" : "语音通话";
    }
}

static inline const char *companion_call_label(const xiaotai_ui_snapshot_t *s)
{
    if (s->call.state == XIAOTAI_UI_CALL_TALKING && s->call_camera_off) {
        if (s->call.video_dir == XIAOTAI_UI_CALL_VIDEO_SENDONLY) return "单向视频（摄像头已关）";
        if (s->call.video_dir == XIAOTAI_UI_CALL_VIDEO_SENDRECV) return "双向视频（摄像头已关）";
    }
    return companion_mode_label(s->call.video_dir, s->call.video || s->call.video_dir || s->call_video_dir);
}

static inline bool companion_camera_control(const xiaotai_ui_snapshot_t *s)
{
    return COMP_HAS_VIDEO_CALL && (s->actions & (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)) &&
           companion_sends(s->call.video_dir) && (companion_sends(s->call_video_dir) || s->call_camera_off);
}

static inline bool companion_downlink(const xiaotai_ui_snapshot_t *s)
{
    return companion_receives(s->call_video_dir) && s->call.video_dir != XIAOTAI_UI_CALL_VIDEO_SENDONLY;
}
