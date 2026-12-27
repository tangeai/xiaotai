// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef struct {
    uint16_t early_ms, late_ms;
    uint32_t rendered, waited, dropped;
} AvSync;

typedef struct {
    enum { XT_AV_RENDER, XT_AV_WAIT, XT_AV_DROP_LATE } action;
    int32_t drift_ms;
    uint32_t wait_ms;
} AvDecision;

/* Single owner. Both timestamps share the audio presentation timeline,
 * less than half a clock range apart. Counters count decisions, including
 * repeated polls of a held frame. Positive drift means video is early. */
AvDecision xt_av_sync(AvSync *s, uint32_t audio_ms, uint32_t video_ms);
