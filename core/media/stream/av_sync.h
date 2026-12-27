// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef struct {
    uint16_t early_ms, late_ms;
    uint32_t rendered, waited, dropped, unsynced;
    uint32_t last_audio_ms, stalled_polls;
} AvSync;

typedef struct {
    enum { XT_AV_RENDER, XT_AV_WAIT, XT_AV_DROP_LATE } action;
    int32_t drift_ms;
    uint32_t wait_ms;
} AvDecision;

/* Zero initialize, then set thresholds (both zero bypass sync). A missing reference, jumps beyond
 * 1 second or three consecutive waits without audio progress fail open.
 * Recheck after at most 100 ms. Single owner. Both timestamps share the audio presentation timeline,
 * less than half a clock range apart. Counters count decisions, including
 * repeated polls of a held frame. Positive drift means video is early. */
AvDecision xt_av_sync(AvSync *s, uint32_t audio_ms, uint32_t video_ms);
