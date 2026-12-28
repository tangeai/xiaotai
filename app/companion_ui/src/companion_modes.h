// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/ui_contract.h"
#include <stdbool.h>

/* Direct C11 builds have no generated product manifest. */
#ifndef XIAOTAI_FEATURE_CALL
#define XIAOTAI_FEATURE_CALL 1
#endif
#ifndef XIAOTAI_FEATURE_WECHAT
#define XIAOTAI_FEATURE_WECHAT 1
#endif
#ifndef XIAOTAI_FEATURE_AI_TALK
#define XIAOTAI_FEATURE_AI_TALK 1
#endif
#ifndef XIAOTAI_FEATURE_ROOM
#define XIAOTAI_FEATURE_ROOM 1
#endif
#ifndef XIAOTAI_FEATURE_LIVE_VIEW
#define XIAOTAI_FEATURE_LIVE_VIEW 1
#endif
#ifndef XIAOTAI_FEATURE_VIDEO_CALL
#define XIAOTAI_FEATURE_VIDEO_CALL 1
#endif

#define COMPANION_DEVICE_CALL (XIAOTAI_FEATURE_CALL || XIAOTAI_FEATURE_VIDEO_CALL)
#define COMPANION_PHONE (COMPANION_DEVICE_CALL || XIAOTAI_FEATURE_WECHAT)
#define COMPANION_VIDEO (XIAOTAI_FEATURE_VIDEO_CALL || XIAOTAI_FEATURE_LIVE_VIEW)

static inline bool companion_call_enabled(bool wechat, bool video)
{
    if (video) return XIAOTAI_FEATURE_VIDEO_CALL && (!wechat || XIAOTAI_FEATURE_WECHAT);
    return wechat ? XIAOTAI_FEATURE_WECHAT : XIAOTAI_FEATURE_CALL;
}

/* Filter only the UI's local copy, before selecting a page, key context or frame. */
static inline xiaotai_err_t companion_snapshot(xiaotai_ui_snapshot_t *s)
{
    const xiaotai_err_t err = xiaotai_ui_snapshot(s);
    if (err) return err;
#if !XIAOTAI_FEATURE_CALL || !XIAOTAI_FEATURE_WECHAT || !XIAOTAI_FEATURE_VIDEO_CALL
    if (!companion_call_enabled(s->call_is_wechat, s->call.video || s->call.video_dir || s->call_video_dir)) {
        s->call = (xiaotai_ui_call_t){0};
        s->call_video_dir = s->call_is_wechat = s->call_camera_off = s->call_mic_muted = 0;
    }
#endif
#if !COMPANION_DEVICE_CALL
    s->device_count = 0;
#endif
#if !XIAOTAI_FEATURE_WECHAT
    s->wechat_count = s->wechat_contacts_revision = 0;
#endif
#if !XIAOTAI_FEATURE_AI_TALK
    s->ai = (xiaotai_ui_session_t){0};
    s->ai_text[0] = 0;
    s->ai_vision_active = s->ai_speaker = 0;
#endif
#if !XIAOTAI_FEATURE_ROOM
    s->room = (xiaotai_ui_session_t){0};
    s->room_code[0] = 0;
    s->room_members = s->ptt = 0;
#endif
#if !XIAOTAI_FEATURE_LIVE_VIEW
    s->view = (xiaotai_ui_session_t){0};
    s->view_video = s->view_talkback = 0;
#endif
    return XIAOTAI_OK;
}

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
    if (!companion_call_enabled(wechat, video)) return 0;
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
    return XIAOTAI_FEATURE_VIDEO_CALL && (s->actions & (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)) &&
           companion_sends(s->call.video_dir) && (companion_sends(s->call_video_dir) || s->call_camera_off);
}

static inline bool companion_downlink(const xiaotai_ui_snapshot_t *s)
{
    return XIAOTAI_FEATURE_VIDEO_CALL && companion_receives(s->call_video_dir) && s->call.video_dir != XIAOTAI_UI_CALL_VIDEO_SENDONLY;
}
