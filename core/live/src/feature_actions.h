// SPDX-License-Identifier: MIT
#pragma once

/* One capability mask for publication, admission and owner dispatch.
 * Unlisted actions (binding, preferences, OTA, etc.) are always available. */
static inline uint64_t live_disabled_actions(void)
{
    return UINT64_C(0)
#if !(XIAOTAI_FEATURE_AI_TALK)
        | (UINT64_C(1) << XIAOTAI_UI_AI_START)
        | (UINT64_C(1) << XIAOTAI_UI_AI_STOP)
        | (UINT64_C(1) << XIAOTAI_UI_AI_INTERRUPT)
        | (UINT64_C(1) << XIAOTAI_UI_AI_SUBMIT)
#endif
#if !(XIAOTAI_FEATURE_ROOM)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_INVITE)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_SYNC)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_JOIN_ASSIGNED)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_CREATE_OPEN)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_CREATE_PROTECTED)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_TALK)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_LISTEN)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_LEAVE)
        | (UINT64_C(1) << XIAOTAI_UI_ROOM_DISCONNECT)
#endif
#if !(XIAOTAI_FEATURE_LIVE_VIEW)
        | (UINT64_C(1) << XIAOTAI_UI_VIEW_OPEN)
        | (UINT64_C(1) << XIAOTAI_UI_VIEW_CLOSE)
        | (UINT64_C(1) << XIAOTAI_UI_VIEW_TALKBACK_STOP)
#endif
#if !(XIAOTAI_FEATURE_CALL)
        | (UINT64_C(1) << XIAOTAI_UI_DIAL)
#endif
#if !(XIAOTAI_FEATURE_WECHAT)
        | (UINT64_C(1) << XIAOTAI_UI_WECHAT_AUDIO_DIAL)
#endif
#if !(XIAOTAI_FEATURE_VIDEO_CALL)
        | (UINT64_C(1) << XIAOTAI_UI_VIDEO_DIAL)
        | (UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDONLY)
        | (UINT64_C(1) << XIAOTAI_UI_DEVICE_VIDEO_SENDRECV)
        | (UINT64_C(1) << XIAOTAI_UI_CALL_CAMERA_TOGGLE)
        | (UINT64_C(1) << XIAOTAI_UI_CALL_VIDEO_ROTATE)
#endif
#if !(XIAOTAI_FEATURE_WECHAT && XIAOTAI_FEATURE_VIDEO_CALL)
        | (UINT64_C(1) << XIAOTAI_UI_WECHAT_VIDEO_DIAL)
        | (UINT64_C(1) << XIAOTAI_UI_ALERT_ARM)
#endif
#if !(CORE_ANY_CALL)
        | (UINT64_C(1) << XIAOTAI_UI_ANSWER)
        | (UINT64_C(1) << XIAOTAI_UI_REJECT)
        | (UINT64_C(1) << XIAOTAI_UI_HANGUP)
        | (UINT64_C(1) << XIAOTAI_UI_CALL_MIC_TOGGLE)
#endif
        ;
}

static inline bool live_action_disabled(uint8_t action)
{
    return action < 64U && (live_disabled_actions() & (UINT64_C(1) << action)) != 0;
}
