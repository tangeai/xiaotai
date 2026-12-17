// SPDX-License-Identifier: MIT
/* 16 kHz board PCM <-> 8 kHz PCMA bridge (xiaotai/media.h). */
#include <string.h>

#include "xiaotai/media.h"

void xiaotai_media_bridge_init(xiaotai_media_bridge_t *bridge)
{
    if (bridge) memset(bridge, 0, sizeof *bridge);
}

xiaotai_err_t xiaotai_media_bridge_open(xiaotai_media_bridge_t *bridge)
{
    if (!bridge) return XIAOTAI_ERR_INVALID_ARG;
    if (bridge->open) return XIAOTAI_ERR_INVALID_STATE;
    xiaotai_media_down2_reset(&bridge->down);
    memset(&bridge->up, 0, sizeof bridge->up);
    bridge->down_primed = false;
    bridge->open = true;
    ++bridge->stats.opens;
    return XIAOTAI_OK;
}

bool xiaotai_media_bridge_close(xiaotai_media_bridge_t *bridge)
{
    if (!bridge || !bridge->open) return false;
    bridge->stats.clipped += bridge->up.clipped;
    bridge->up.clipped = 0;
    bridge->open = false;
    ++bridge->stats.closes;
    return true;
}

bool xiaotai_media_bridge_is_open(const xiaotai_media_bridge_t *bridge) { return bridge && bridge->open; }

xiaotai_err_t xiaotai_media_bridge_uplink(xiaotai_media_bridge_t *bridge, const int16_t *pcm, size_t samples,
                                          uint8_t *pcma, size_t capacity, size_t *size)
{
    if (!bridge || !pcm || !pcma || !size) return XIAOTAI_ERR_INVALID_ARG;
    *size = 0;
    if (!bridge->open) {
        ++bridge->stats.refused;
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (samples != XIAOTAI_MEDIA_BOARD_FRAME || capacity < XIAOTAI_MEDIA_NET_FRAME) {
        ++bridge->stats.refused;
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    int16_t narrow[XIAOTAI_MEDIA_NET_FRAME];
    const size_t n = xiaotai_media_down2_process(&bridge->down, pcm, samples, narrow, XIAOTAI_MEDIA_NET_FRAME);
    xiaotai_media_alaw_encode(narrow, n, pcma);
    *size = n;
    ++bridge->stats.frames_up;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_media_bridge_downlink(xiaotai_media_bridge_t *bridge, const uint8_t *pcma, size_t size,
                                            int16_t *pcm, size_t capacity, size_t *samples)
{
    if (!bridge || !pcma || !pcm || !samples) return XIAOTAI_ERR_INVALID_ARG;
    *samples = 0;
    if (!bridge->open) {
        ++bridge->stats.refused;
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (size == 0 || size > XIAOTAI_MEDIA_NET_FRAME_MAX || capacity < 2U * size) {
        ++bridge->stats.refused;
        return XIAOTAI_ERR_INVALID_SIZE;
    }
    int16_t narrow[XIAOTAI_MEDIA_NET_FRAME_MAX];
    xiaotai_media_alaw_decode(pcma, size, narrow);
    if (!bridge->down_primed) {
        xiaotai_media_up2_reset(&bridge->up, narrow[0]);
        bridge->down_primed = true;
    }
    *samples = xiaotai_media_up2_process(&bridge->up, narrow, size, pcm, capacity);
    ++bridge->stats.frames_down;
    return XIAOTAI_OK;
}
