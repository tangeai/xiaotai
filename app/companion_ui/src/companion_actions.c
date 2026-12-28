// SPDX-License-Identifier: MIT
#include "companion_actions.h"
#include "companion_modes.h"

void companion_wipe(void *ptr, size_t len)
{
    volatile unsigned char *p = (volatile unsigned char *)ptr;
    if (!p) return;
    while (len--) *p++ = 0U;
}

xiaotai_err_t companion_post_action(uint8_t action, uint64_t generation, uint16_t value, uint8_t muted,
                                    const xiaotai_ui_room_invite_t *invite)
{
    /* Also guard stale tickets and non-page callers before touching the queue. */
#if !XIAOTAI_FEATURE_CALL || !XIAOTAI_FEATURE_WECHAT || !XIAOTAI_FEATURE_VIDEO_CALL || \
    !XIAOTAI_FEATURE_AI_TALK || !XIAOTAI_FEATURE_ROOM || !XIAOTAI_FEATURE_LIVE_VIEW
    switch (action) {
#if !XIAOTAI_FEATURE_AI_TALK
    case XIAOTAI_UI_AI_START:
    case XIAOTAI_UI_AI_SUBMIT:
    case XIAOTAI_UI_AI_STOP:
    case XIAOTAI_UI_AI_INTERRUPT:
#endif
#if !XIAOTAI_FEATURE_CALL
    case XIAOTAI_UI_DIAL:
#endif
#if !XIAOTAI_FEATURE_WECHAT
    case XIAOTAI_UI_WECHAT_AUDIO_DIAL:
#endif
#if !XIAOTAI_FEATURE_VIDEO_CALL || !XIAOTAI_FEATURE_WECHAT
    case XIAOTAI_UI_WECHAT_VIDEO_DIAL:
#endif
#if !XIAOTAI_FEATURE_VIDEO_CALL
    case XIAOTAI_UI_VIDEO_DIAL:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDONLY:
    case XIAOTAI_UI_DEVICE_VIDEO_SENDRECV:
    case XIAOTAI_UI_CALL_CAMERA_TOGGLE:
    case XIAOTAI_UI_CALL_VIDEO_ROTATE:
#endif
#if !COMPANION_PHONE
    case XIAOTAI_UI_CONTACTS_REFRESH:
    case XIAOTAI_UI_ANSWER:
    case XIAOTAI_UI_REJECT:
    case XIAOTAI_UI_HANGUP:
    case XIAOTAI_UI_CALL_MIC_TOGGLE:
#endif
#if !XIAOTAI_FEATURE_ROOM
    case XIAOTAI_UI_ROOM_SYNC:
    case XIAOTAI_UI_ROOM_JOIN:
    case XIAOTAI_UI_ROOM_TALK:
    case XIAOTAI_UI_ROOM_LISTEN:
    case XIAOTAI_UI_ROOM_LEAVE:
    case XIAOTAI_UI_ROOM_JOIN_INVITE:
    case XIAOTAI_UI_ROOM_JOIN_ASSIGNED:
    case XIAOTAI_UI_ROOM_CREATE_OPEN:
    case XIAOTAI_UI_ROOM_CREATE_PROTECTED:
    case XIAOTAI_UI_ROOM_DISCONNECT:
#endif
#if !XIAOTAI_FEATURE_LIVE_VIEW
    case XIAOTAI_UI_VIEW_OPEN:
    case XIAOTAI_UI_VIEW_CLOSE:
    case XIAOTAI_UI_VIEW_TALKBACK_STOP:
#endif
        return XIAOTAI_ERR_NOT_SUPPORTED;
    default:
        break;
    }
#endif
#if !XIAOTAI_FEATURE_AI_TALK
    if (action == XIAOTAI_UI_SETTING_SET &&
        (muted == XIAOTAI_UI_SETTING_AI_VISION || muted == XIAOTAI_UI_SETTING_VOICE_WAKE ||
         muted == XIAOTAI_UI_SETTING_WAKE_SENSITIVITY))
        return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
    xiaotai_ui_request_t req = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = (uint16_t)sizeof(req),
        .action = action,
        .muted = muted,
        .value = value,
        .generation = generation,
    };
    if (invite) req.invite = *invite;
    const xiaotai_err_t err = xiaotai_ui_post(&req);
    companion_wipe(&req.invite, sizeof req.invite);
    return err;
}
