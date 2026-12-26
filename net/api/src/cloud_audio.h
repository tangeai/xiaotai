// SPDX-License-Identifier: MIT
#pragma once
/* Private to the cloud adapters. The media owner, not the transport,
 * validates decoded duration. Never infer a codec from a packet size. */
#include "xiaotai/media_frame.h"
#include "xiaotai/rtc_backend.h"

typedef struct {
    bool fixed, packets;
} CloudAudioCaps;

static inline CloudAudioCaps cloud_audio_caps(const xiaotai_rtc_caps_t *caps)
{
    return (CloudAudioCaps){.fixed = caps && caps->alaw_16k_up_opus_16k_down,
                            .packets = caps && caps->opus_16k_duplex};
}

static inline xiaotai_err_t cloud_audio_check(xiaotai_media_audio_pair_t pair,
                                              CloudAudioCaps caps, bool ready)
{
    if (pair.up == XIAOTAI_AUDIO_UP_PCMA_8K && pair.down == XIAOTAI_AUDIO_DOWN_PCMA_8K)
        return XIAOTAI_OK;
    if (pair.down == XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS) {
        if (pair.up != XIAOTAI_AUDIO_UP_PCMA_8K) return XIAOTAI_ERR_INVALID_ARG;
        if (!ready) return XIAOTAI_ERR_BUSY;
        return caps.packets ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const bool fixed = pair.up == XIAOTAI_AUDIO_UP_ALAW_16K && pair.down == XIAOTAI_AUDIO_DOWN_OPUS_16K;
    if (!fixed && ((pair.up != XIAOTAI_AUDIO_UP_PCMA_8K && pair.up != XIAOTAI_AUDIO_UP_OPUS_16K) ||
                   (pair.down != XIAOTAI_AUDIO_DOWN_PCMA_8K && pair.down != XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET)))
        return XIAOTAI_ERR_INVALID_ARG;
    if (!ready)
        return XIAOTAI_ERR_BUSY;
    return (fixed ? caps.fixed : caps.packets) ? XIAOTAI_OK : XIAOTAI_ERR_NOT_SUPPORTED;
}

static inline bool cloud_audio_up(xiaotai_audio_uplink_t up, const xiaotai_media_frame_t *f)
{
    if (!f->size || f->key)
        return false;
    switch (up) {
    case XIAOTAI_AUDIO_UP_PCMA_8K:
        return f->format == XIAOTAI_FRAME_PCMA && f->size == XIAOTAI_PCMA_UP_BYTES;
    case XIAOTAI_AUDIO_UP_ALAW_16K:
        return f->format == XIAOTAI_FRAME_ALAW_16K && f->size == XIAOTAI_ALAW_16K_UP_BYTES;
    case XIAOTAI_AUDIO_UP_OPUS_16K:
        return f->format == XIAOTAI_FRAME_OPUS_16K;
    default:
        return false;
    }
}

/* Called only for a validated up selection. */
static inline uint8_t cloud_audio_codec(xiaotai_audio_uplink_t up)
{
    return up == XIAOTAI_AUDIO_UP_OPUS_16K ? XIAOTAI_RTC_AUDIO_OPUS_16K :
           up == XIAOTAI_AUDIO_UP_ALAW_16K ? XIAOTAI_RTC_AUDIO_ALAW_16K : XIAOTAI_RTC_AUDIO_PCMA_8K;
}

static inline bool cloud_audio_down(xiaotai_audio_downlink_t down, uint8_t codec,
                                    xiaotai_media_frame_t *f)
{
    if (!f->data || !f->size || f->key)
        return false;
    if (down == XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS)
        down = codec == XIAOTAI_RTC_AUDIO_PCMA_8K ? XIAOTAI_AUDIO_DOWN_PCMA_8K
                                                  : XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET;
    if (down == XIAOTAI_AUDIO_DOWN_PCMA_8K) {
        if (codec != XIAOTAI_RTC_AUDIO_PCMA_8K || f->size > XIAOTAI_PCMA_DOWN_MAX)
            return false;
        f->format = XIAOTAI_FRAME_PCMA;
        return true;
    }
    if (codec != XIAOTAI_RTC_AUDIO_OPUS_16K ||
        (down != XIAOTAI_AUDIO_DOWN_OPUS_16K && down != XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET))
        return false;
    f->format = XIAOTAI_FRAME_OPUS_16K;
    return true;
}
