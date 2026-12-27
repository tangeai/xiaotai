// SPDX-License-Identifier: MIT
#include "av_sync.h"

AvDecision xt_av_sync(AvSync *s, uint32_t audio_ms, uint32_t video_ms)
{
    uint32_t delta = video_ms - audio_ms;
    int32_t drift = delta <= INT32_MAX ? (int32_t)delta : -1 - (int32_t)~delta;
    if (!s || (!s->early_ms && !s->late_ms)) return (AvDecision){XT_AV_RENDER, drift, 0};
    if (audio_ms != s->last_audio_ms) s->stalled_polls = 0;
    s->last_audio_ms = audio_ms;
    if (drift > 1000 || drift < -1000 || s->stalled_polls >= 3) {
        ++s->unsynced;
        ++s->rendered;
        return (AvDecision){XT_AV_RENDER, drift, 0};
    }
    if (drift > s->early_ms) {
        ++s->stalled_polls;
        ++s->waited;
        uint32_t wait = delta - s->early_ms;
        return (AvDecision){XT_AV_WAIT, drift, wait > 100 ? 100 : wait};
    }
    if (drift < -(int32_t)s->late_ms) {
        ++s->dropped;
        return (AvDecision){XT_AV_DROP_LATE, drift, 0};
    }
    ++s->rendered;
    return (AvDecision){XT_AV_RENDER, drift, 0};
}
