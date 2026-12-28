// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef struct {
    uint16_t early_ms, late_ms;
    uint32_t rendered, waited, dropped, unsynced;
    uint32_t last_audio_ms, stalled_polls;
    uint32_t local_polls, reference_ms, last_now_ms, audio_tick_ms;
    enum { XT_AV_IDLE, XT_AV_AUDIO, XT_AV_STALLED, XT_AV_LOCAL } clock;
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

/* Timed variant. Pass the played audio timestamp, or NULL for muted/missing
 * audio. now_ms is a wrapping monotonic clock. With no prior audio the first
 * video anchors local playback. Frozen audio switches to local time after
 * 100 ms until the next audio advance.
 * Poll at least once per second during playback.
 * Use one variant per stream. Reset clears clocks and counters, keeping limits. */
AvDecision xt_av_sync_at(AvSync *s, const uint32_t *audio_ms, uint32_t video_ms, uint32_t now_ms);
void xt_av_sync_reset(AvSync *s);
