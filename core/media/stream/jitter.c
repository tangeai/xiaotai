// SPDX-License-Identifier: MIT
#include "jitter.h"
#include "xiaotai/media.h"

enum { MIN_MS = 40, MAX_MS = 160 };

_Static_assert(XT_JITTER_SLOTS >= MAX_MS / XIAOTAI_MEDIA_FRAME_MS + 3,
               "jitter capacity must cover maximum delay and device slices");

void xt_jitter_init(Jitter *q, bool timestamps)
{
    if (!q) return;
    *q = (Jitter){.timestamps = timestamps, .stats.target_ms = MIN_MS};
}

/* Snap relative to the cursor so wrapping at 2^32 does not shift phase.
 * Preserve the original timestamp in the borrowed frame descriptor. */
static uint32_t key(const Jitter *q, JitterFrame f)
{
    if (!q->timestamps) return f.seq;
    if (!q->started) return f.media_ms;
    uint32_t delta = f.media_ms - q->expected;
    bool negative = delta > INT32_MAX;
    uint32_t distance = negative ? 0u - delta : delta;
    /* Break half-slot ties toward the later slot on either side of zero. */
    uint32_t bias = XIAOTAI_MEDIA_FRAME_MS / 2 - (negative ? 1u : 0u);
    uint32_t rounded = (distance + bias) / XIAOTAI_MEDIA_FRAME_MS * XIAOTAI_MEDIA_FRAME_MS;
    return negative ? q->expected - rounded : q->expected + rounded;
}

/* Modular signed interval expressed in unsigned milliseconds. */
static uint32_t interval(const Jitter *q, uint32_t id, uint32_t reference)
{
    if (q->timestamps) return id - reference;
    uint32_t frames = (uint16_t)(id - reference);
    if (frames > INT16_MAX) frames -= 65536u;
    return frames * XIAOTAI_MEDIA_FRAME_MS;
}

static bool before(const Jitter *q, uint32_t a, uint32_t b)
{
    return q->timestamps ? a - b > INT32_MAX : (uint16_t)(a - b) > INT16_MAX;
}

/* Peak transit-time variation with fast attack and slow release. Only
 * forward packets update the reference, so gaps cancel in both clocks.
 * The deadline tracks the target without skipping media positions. */
static void adapt(Jitter *q, uint32_t id, uint32_t arrival)
{
    uint32_t delta = (arrival - q->last_arrival) - interval(q, id, q->last_id);
    uint32_t jitter = delta > INT32_MAX ? 0u - delta : delta;
    uint32_t desired = jitter >= MAX_MS - MIN_MS ? MAX_MS : MIN_MS + jitter;
    uint32_t target = q->stats.target_ms;
    q->stats.target_ms = desired >= target ? desired : target - 1;
}

static bool initialized(const Jitter *q)
{
    return q && q->stats.target_ms >= MIN_MS && q->stats.target_ms <= MAX_MS &&
           q->count <= XT_JITTER_SLOTS;
}

JitterSnapshot xt_jitter_snapshot(const Jitter *q)
{
    if (!initialized(q)) return (JitterSnapshot){0};
    const JitterStats *s = &q->stats;
    /* Every accepted borrow stays queued until played or reset. */
    return (JitterSnapshot){
        .enqueued = s->played + q->count,
        .popped = s->played,
        .reordered = s->reordered,
        .duplicate = s->duplicates,
        .late_drop = s->late_drop,
        .overflow_drop = s->overflow_drop,
        .plc_needed = s->underrun,
        .current_depth = q->count,
        .target_depth = (s->target_ms + XIAOTAI_MEDIA_FRAME_MS - 1) / XIAOTAI_MEDIA_FRAME_MS,
    };
}

bool xt_jitter_push(Jitter *q, JitterFrame f, uint32_t arrival)
{
    if (!initialized(q) || !f.data || !f.size) return false;
    /* A silent sender may freeze sequence numbers or change timestamp phase.
     * Never reset while a borrowed frame is pending. */
    if (!q->count && q->started && arrival - q->last_arrival > MAX_MS &&
        (q->empty_losses >= 5 || arrival - q->last_arrival > 2 * MAX_MS)) {
        q->started = q->playing = false;
        q->missing_mask = 0;
        q->empty_losses = 0;
        q->stats.target_ms = MIN_MS;
    }
    ++q->stats.received;
    uint32_t id = key(q, f);
    bool forward = q->started && before(q, q->last_id, id);
    if (q->playing && before(q, id, q->expected)) {
        /* A previously unseen late frame measures a delay step. Ignore
         * retransmissions of already played frames for clock recovery. */
        uint32_t age = interval(q, q->expected, id) / XIAOTAI_MEDIA_FRAME_MS;
        if (age && age <= 32) {
            uint32_t bit = 1u << (age - 1);
            if (q->missing_mask & bit) adapt(q, id, arrival);
            q->missing_mask &= ~bit;
        } else if (forward) {
            adapt(q, id, arrival);
        }
        if (forward) {
            q->last_arrival = arrival;
            q->last_id = id;
            if (!q->count) q->base_ms = arrival + MIN_MS - q->stats.target_ms;
        }
        if (!forward || q->count || age <= 1) {
            ++q->stats.late_drop;
            return false;
        }
        /* The cursor has run at least two frames ahead of a progressing
         * sender. Re-prime from this unseen frame instead of discarding
         * a whole talkspurt while the sender catches up. */
        q->expected = id;
        q->empty_losses = q->missing_mask = 0;
        forward = false;
    }
    unsigned pos = 0;
    while (pos < q->count && before(q, key(q, q->slots[pos]), id)) ++pos;
    if (pos < q->count && key(q, q->slots[pos]) == id) {
        ++q->stats.duplicates;
        return false;
    }
    if (q->count == XT_JITTER_SLOTS) {
        ++q->stats.overflow_drop;
        return false;
    }
    if (forward) {
        adapt(q, id, arrival);
        /* Slew the local origin by at most 1 ms per frame toward the
         * observed transit offset. This absorbs sustained clock skew
         * without transferring individual arrival spikes to the DAC. */
        uint32_t offset = arrival - q->base_ms - interval(q, id, q->expected);
        if (offset && offset <= INT32_MAX) ++q->base_ms;
        else if (offset > INT32_MAX) --q->base_ms;
    }
    if (!q->started) {
        q->started = true;
        q->expected = id;
        q->base_ms = arrival;
    }
    if (pos < q->count) {
        ++q->stats.reordered;
        if (q->playing) adapt(q, id, arrival);
        if (!q->playing && !pos) q->expected = id;
    } else {
        q->last_arrival = arrival;
        q->last_id = id;
    }
    for (unsigned i = q->count; i > pos; --i) q->slots[i] = q->slots[i - 1];
    q->slots[pos] = f;
    ++q->count;
    return true;
}

JitterResult xt_jitter_pop(Jitter *q, uint32_t now, JitterFrame *out)
{
    if (!initialized(q) || !out || !q->started) return XT_JITTER_WAIT;
    if (now - (q->base_ms + q->stats.target_ms) > INT32_MAX) return XT_JITTER_WAIT;
    q->playing = true;
    q->base_ms += XIAOTAI_MEDIA_FRAME_MS;
    uint32_t id = q->expected;
    bool ready = q->count && key(q, q->slots[0]) == id;
    q->expected = q->timestamps ? id + XIAOTAI_MEDIA_FRAME_MS : (uint16_t)(id + 1);
    q->missing_mask = (q->missing_mask << 1) | (ready ? 0u : 1u);
    if (!ready) {
        if (!q->count && q->empty_losses < 5) ++q->empty_losses;
        ++q->stats.underrun;
        return XT_JITTER_MISSING;
    }
    q->empty_losses = 0;
    *out = q->slots[0];
    --q->count;
    for (unsigned i = 0; i < q->count; ++i) q->slots[i] = q->slots[i + 1];
    ++q->stats.played;
    return XT_JITTER_PLAY;
}

bool xt_alaw_slice(JitterFrame *cursor, JitterFrame *out)
{
    if (!cursor || !out || cursor == out || !cursor->data || !cursor->size) return false;
    *out = *cursor;
    if (out->size > XIAOTAI_MEDIA_NET_FRAME) out->size = XIAOTAI_MEDIA_NET_FRAME;
    cursor->data += out->size;
    cursor->size -= out->size;
    cursor->media_ms += out->size / 8;
    ++cursor->seq;
    return true;
}
