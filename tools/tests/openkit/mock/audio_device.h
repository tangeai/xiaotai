// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* Only the native owner/control surface. No microphone or speaker API. */
typedef enum {
    DEMO_AI_AUDIO_OWNER_NONE,
    DEMO_AI_AUDIO_OWNER_AI,
    DEMO_AI_AUDIO_OWNER_WECHAT,
    DEMO_AI_AUDIO_OWNER_DEVICE,
    DEMO_AI_AUDIO_OWNER_LIVE,
    DEMO_AI_AUDIO_OWNER_GROUP_ROOM,
#if TIRTC_RECORDER
    DEMO_AI_AUDIO_OWNER_RECORDER,
#endif
    DEMO_AI_AUDIO_OWNER_COUNT
} demo_ai_audio_owner_e;

typedef struct {
    demo_ai_audio_owner_e owner;
    uint32_t generation;
} demo_ai_audio_lease_t;
#define DEMO_AI_AUDIO_ERR_INVALID_LEASE (-30)
#define DEMO_AI_AUDIO_ERR_BUSY (-31)

typedef void (*demo_audio_return_fn)(uint32_t token);
int demo_audio_claim(demo_ai_audio_owner_e owner, demo_ai_audio_lease_t *lease,
                     uint32_t token, demo_audio_return_fn returned);
int demo_ai_audio_acquire(demo_ai_audio_owner_e owner, demo_ai_audio_lease_t *lease);
#if TIRTC_RECORDER
void demo_ai_audio_retry_recorder(void);
#endif
