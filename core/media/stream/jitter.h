// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Set consistently across translation units. Reserve eight delay slots
 * plus three possible slices from one device input. */
#ifndef XT_JITTER_SLOTS
#define XT_JITTER_SLOTS 16
#endif
typedef struct {
    const uint8_t *data;
    unsigned size;
    uint32_t media_ms;
    uint16_t seq;
} JitterFrame;

typedef struct {
    uint32_t received, played, late_drop, overflow_drop, reordered, underrun, duplicates, target_ms;
} JitterStats;

typedef struct {
    uint32_t enqueued, popped, reordered, duplicate, late_drop, overflow_drop, plc_needed;
    unsigned current_depth, target_depth;
} JitterSnapshot;

typedef struct {
    JitterStats stats;
    JitterFrame slots[XT_JITTER_SLOTS];
    unsigned count;
    uint32_t base_ms, last_arrival, last_id, expected;
    uint32_t empty_losses, missing_mask;
    bool timestamps, started, playing;
} Jitter;

typedef enum { XT_JITTER_WAIT, XT_JITTER_PLAY, XT_JITTER_MISSING } JitterResult;

/* Single owner, fixed 20 ms cadence. Order by 16-bit sequence or by
 * 32-bit sender milliseconds rounded to the nearest slot. Reset between streams and
 * on discontinuities exceeding half the corresponding counter range.
 * Accepted payloads stay borrowed until pop or reset. */
void xt_jitter_init(Jitter *q, bool timestamps);
/* Owner-only snapshot since init. Depth is measured in 20 ms frames,
 * rounding the target up. Counters wrap modulo 2^32. */
JitterSnapshot xt_jitter_snapshot(const Jitter *q);
bool xt_jitter_push(Jitter *q, JitterFrame frame, uint32_t arrival_ms);
/* Local monotonic ms, same clock as arrival. Poll until WAIT.
 * Shrinking delay may release two frames per tick. MISSING advances one frame for PLC. Only PLAY writes out. */
JitterResult xt_jitter_pop(Jitter *q, uint32_t now_ms, JitterFrame *out);

/* Consume one borrowed 8 kHz A-law slice, retaining even a short tail.
 * Reassemble partial tails before fixed-cadence playout. The cursor's
 * sequence is a caller-supplied frame number, independent of transport.
 * Use distinct objects and start a fresh cursor after a fractional-ms tail. */
bool xt_alaw_slice(JitterFrame *cursor, JitterFrame *out);
