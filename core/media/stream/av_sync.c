// SPDX-License-Identifier: MIT
#include "av_sync.h"
#include <stdbool.h>

enum { MAX_GAP_MS = 1000, MAX_WAIT_MS = 100, STALL_POLLS = 3 };

static int32_t difference(uint32_t video, uint32_t reference)
{
    uint32_t delta = video - reference;
    return delta <= INT32_MAX ? (int32_t)delta : -1 - (int32_t)~delta;
}

static AvDecision decide(AvSync *s, int32_t drift, bool discontinuity)
{
    if (!s || (!s->early_ms && !s->late_ms)) return (AvDecision){XT_AV_RENDER, drift, 0};
    if (discontinuity || drift > MAX_GAP_MS || drift < -MAX_GAP_MS) {
        ++s->unsynced;
        ++s->rendered;
        return (AvDecision){XT_AV_RENDER, drift, 0};
    }
    if (drift > s->early_ms) {
        ++s->waited;
        uint32_t wait = (uint32_t)drift - s->early_ms;
        return (AvDecision){XT_AV_WAIT, drift, wait > MAX_WAIT_MS ? MAX_WAIT_MS : wait};
    }
    if (drift < -(int32_t)s->late_ms) {
        ++s->dropped;
        return (AvDecision){XT_AV_DROP_LATE, drift, 0};
    }
    ++s->rendered;
    return (AvDecision){XT_AV_RENDER, drift, 0};
}

AvDecision xt_av_sync(AvSync *s, uint32_t audio_ms, uint32_t video_ms)
{
    int32_t drift = difference(video_ms, audio_ms);
    if (!s || (!s->early_ms && !s->late_ms)) return (AvDecision){XT_AV_RENDER, drift, 0};
    if (audio_ms != s->last_audio_ms) s->stalled_polls = 0;
    s->last_audio_ms = audio_ms;
    AvDecision d = decide(s, drift, s->stalled_polls >= STALL_POLLS);
    if (d.action == XT_AV_WAIT) ++s->stalled_polls;
    return d;
}

void xt_av_sync_reset(AvSync *s)
{
    if (s) *s = (AvSync){.early_ms = s->early_ms, .late_ms = s->late_ms};
}

AvDecision xt_av_sync_at(AvSync *s, const uint32_t *audio_ms, uint32_t video_ms, uint32_t now_ms)
{
    if (!s || (!s->early_ms && !s->late_ms)) return (AvDecision){XT_AV_RENDER, 0, 0};
    uint32_t elapsed = now_ms - s->last_now_ms;
    bool jump = s->clock != XT_AV_IDLE && elapsed > MAX_GAP_MS;
    s->last_now_ms = now_ms;
    bool tracking = s->clock == XT_AV_AUDIO || s->clock == XT_AV_STALLED;
    bool frozen = audio_ms && tracking && *audio_ms == s->last_audio_ms;
    if (frozen && (s->clock == XT_AV_STALLED || now_ms - s->audio_tick_ms >= MAX_WAIT_MS)) {
        /* Include time already spent waiting, then advance from the local anchor. */
        if (s->clock == XT_AV_AUDIO) elapsed = now_ms - s->audio_tick_ms;
        s->clock = XT_AV_STALLED;
        s->reference_ms += elapsed;
    } else if (audio_ms) {
        /* Unsigned subtraction also detects backwards resets across zero. */
        if (tracking && *audio_ms - s->last_audio_ms > MAX_GAP_MS) jump = true;
        if (!frozen) s->audio_tick_ms = now_ms;
        s->clock = XT_AV_AUDIO;
        s->last_audio_ms = *audio_ms;
        s->reference_ms = *audio_ms;
    } else {
        s->reference_ms = s->clock == XT_AV_IDLE ? video_ms : s->reference_ms + elapsed;
        s->clock = XT_AV_LOCAL;
    }
    int32_t drift = difference(video_ms, s->reference_ms);
    if (s->clock != XT_AV_AUDIO) {
        ++s->local_polls;
        if (jump || drift > MAX_GAP_MS || drift < -MAX_GAP_MS) s->reference_ms = video_ms;
    }
    return decide(s, drift, jump);
}
