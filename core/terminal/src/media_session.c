// SPDX-License-Identifier: MIT
/* The product workers keep their original entry points and task priorities.
 * The business owner requests a ticket before opening a media path. The
 * physical implementation only reports confirmed retirement of that ticket. */
#include "xiaotai/terminal/terminal.h"
#include "xiaotai_terminal_config.h"
#include "audio_device.h"

static xiaotai_terminal_actor_t audio_actor(demo_ai_audio_owner_e owner)
{
    switch (owner) {
    case DEMO_AI_AUDIO_OWNER_AI:     return XT_AI;
    case DEMO_AI_AUDIO_OWNER_WECHAT: return XT_WECHAT;
    case DEMO_AI_AUDIO_OWNER_DEVICE: return XT_CALL;
    case DEMO_AI_AUDIO_OWNER_LIVE:   return XT_LIVE;
#ifdef HWDEMO_GROUP_ROOM_EN
    case DEMO_AI_AUDIO_OWNER_GROUP_ROOM: return XT_ROOM;
#endif
#if TIRTC_RECORDER
    case DEMO_AI_AUDIO_OWNER_RECORDER: return XT_RECORDER;
#endif
    default: return XT_IDLE;
    }
}

static void audio_returned(uint32_t ticket)
{
    (void)xiaotai_terminal_close(XT_AUDIO, ticket);
}

int demo_ai_audio_acquire(demo_ai_audio_owner_e owner, demo_ai_audio_lease_t *lease)
{
    if (!lease || owner <= DEMO_AI_AUDIO_OWNER_NONE || owner >= DEMO_AI_AUDIO_OWNER_COUNT)
        return DEMO_AI_AUDIO_ERR_INVALID_LEASE;
#if TIRTC_RECORDER
    /* The previous recorder may have deferred its physical release. Retry it
     * before requesting a new lease, including when the next user is a call. */
    demo_ai_audio_retry_recorder();
#endif
    uint32_t ticket = xiaotai_terminal_open(XT_AUDIO, audio_actor(owner));
    if (!ticket) return DEMO_AI_AUDIO_ERR_BUSY;
    int result = demo_audio_claim(owner, lease, ticket, audio_returned);
    if (result) audio_returned(ticket);
    return result;
}

#if XIAOTAI_ENABLE_VIDEO_CALL || XIAOTAI_ENABLE_LIVE_VIEW
/* Run on the original worker task. The job is caller-owned and private to
 * that task. Processing includes the camera/DMA retirement fence. */
void xiaotai_terminal_video_run(const xt_video_ops_t *ops, void *job)
{
    for (;;) {
        xiaotai_terminal_actor_t actor = ops->next(job);
        uint32_t ticket = xiaotai_terminal_open(XT_VIDEO, actor);
        ops->process(job, ticket != 0);
        if (ticket) (void)xiaotai_terminal_close(XT_VIDEO, ticket);
        ops->retire(job);
    }
}

#if TIRTC_RECORDER
bool xiaotai_terminal_capture_claim(bool (*reserve)(uint32_t))
{
    uint32_t ticket = xiaotai_terminal_open(XT_CAPTURE, XT_RECORDER);
    if (!ticket) return false;
    if (reserve(ticket)) return true;
    (void)xiaotai_terminal_close(XT_CAPTURE, ticket);
    return false;
}

void xiaotai_terminal_capture_return(uint32_t (*release)(void))
{
    uint32_t ticket = release();
    if (ticket) (void)xiaotai_terminal_close(XT_CAPTURE, ticket);
}
#endif
#endif
