// SPDX-License-Identifier: MIT
#pragma once

/* Audio selection shared by the control and standard-frame interfaces.
 * Directions are relative to the device. These values select formats for
 * a generation, not frame tags, stream numbers or transport codec IDs. */
typedef enum {
    XIAOTAI_AUDIO_UP_PCMA_8K = 0, /* mono G.711 A-law, 20 ms */
    XIAOTAI_AUDIO_UP_ALAW_16K     /* mono A-law, 20 ms */
} xiaotai_audio_uplink_t;

typedef enum {
    XIAOTAI_AUDIO_DOWN_PCMA_8K = 0, /* mono G.711 A-law, up to 40 ms */
    XIAOTAI_AUDIO_DOWN_OPUS_16K     /* mono Opus, 20 ms decoded at 16 kHz */
} xiaotai_audio_downlink_t;

/* Valid pairs are PCMA/PCMA (the zero default) and ALAW/OPUS.
 * Selecting a pair never enables a disabled direction. */
typedef struct {
    xiaotai_audio_uplink_t up;
    xiaotai_audio_downlink_t down;
} xiaotai_media_audio_pair_t;
