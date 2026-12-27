// SPDX-License-Identifier: MIT
#include "av_sync.h"

AvDecision xt_av_sync(AvSync *s, uint32_t audio_ms, uint32_t video_ms)
{
    uint32_t delta = video_ms - audio_ms;
    int32_t drift = delta <= INT32_MAX ? (int32_t)delta : -1 - (int32_t)~delta;
    if (drift > s->early_ms) {
        ++s->waited;
        return (AvDecision){XT_AV_WAIT, drift, delta - s->early_ms};
    }
    if (drift < -(int32_t)s->late_ms) {
        ++s->dropped;
        return (AvDecision){XT_AV_DROP_LATE, drift, 0};
    }
    ++s->rendered;
    return (AvDecision){XT_AV_RENDER, drift, 0};
}
