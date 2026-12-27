// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

enum { XT_JITTER_SLOTS = 16 };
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
    JitterStats stats;
    JitterFrame slots[XT_JITTER_SLOTS];
    unsigned count;
    uint32_t base_ms, last_arrival, last_media, expected;
    bool timestamps, started, playing;
} Jitter;

typedef enum { XT_JITTER_WAIT, XT_JITTER_PLAY, XT_JITTER_MISSING } JitterResult;

/* Single owner, fixed 20 ms cadence. Order by 16-bit sequence or by
 * frame-aligned 32-bit sender milliseconds. Reset between streams and
 * on discontinuities exceeding half the corresponding counter range.
 * Accepted payloads stay borrowed until pop or reset. */
void xt_jitter_init(Jitter *q, bool timestamps);
bool xt_jitter_push(Jitter *q, JitterFrame frame, uint32_t arrival_ms);
/* Local monotonic ms, same clock as arrival. Poll until WAIT. MISSING
 * advances one frame for PLC. Only PLAY writes out. */
JitterResult xt_jitter_pop(Jitter *q, uint32_t now_ms, JitterFrame *out);

/* Consume one borrowed 8 kHz A-law slice, retaining even a short tail.
 * Reassemble partial tails before fixed-cadence playout. The cursor's
 * sequence is a caller-supplied frame number, independent of transport. */
bool xt_alaw_slice(JitterFrame *cursor, JitterFrame *out);
