// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/terminal/terminal.h"

/* Included by the audio implementation after its native definitions. Keep
 * this mapping explicit: the native enum depends on optional services. */
static inline xiaotai_terminal_actor_t xt_audio_actor(demo_ai_audio_owner_e owner)
{
    switch (owner) {
    case DEMO_AI_AUDIO_OWNER_AI:     return XT_AI;
    case DEMO_AI_AUDIO_OWNER_WECHAT: return XT_WECHAT;
    case DEMO_AI_AUDIO_OWNER_DEVICE: return XT_CALL;
    case DEMO_AI_AUDIO_OWNER_LIVE:   return XT_LIVE;
#ifdef HWDEMO_GROUP_ROOM_EN
    case DEMO_AI_AUDIO_OWNER_GROUP_ROOM: return XT_ROOM;
#endif
#if defined(TIRTC_RECORDER) && TIRTC_RECORDER
    case DEMO_AI_AUDIO_OWNER_RECORDER: return XT_RECORDER;
#endif
    default: return XT_IDLE;
    }
}
