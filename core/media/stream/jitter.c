// SPDX-License-Identifier: MIT
#include "jitter.h"
#include "xiaotai/media.h"

enum { MIN_MS = 40, MAX_MS = 160 };

void xt_jitter_init(Jitter *q, bool timestamps)
{
    *q = (Jitter){.timestamps = timestamps, .stats.target_ms = MIN_MS};
}

static uint32_t key(const Jitter *q, JitterFrame f)
{
    return q->timestamps ? f.media_ms : f.seq;
}

static bool before(const Jitter *q, uint32_t a, uint32_t b)
{
    return q->timestamps ? a - b > INT32_MAX : (uint16_t)(a - b) > INT16_MAX;
}

/* Peak transit-time variation with fast attack and slow release. Only
 * forward packets update the reference, so gaps cancel in both clocks.
 * The deadline tracks the target without skipping media positions. */
static void adapt(Jitter *q, JitterFrame f, uint32_t arrival)
{
    uint32_t delta = (arrival - q->last_arrival) - (f.media_ms - q->last_media);
    uint32_t jitter = delta > INT32_MAX ? 0u - delta : delta;
    uint32_t desired = jitter >= MAX_MS - MIN_MS ? MAX_MS : MIN_MS + jitter;
    uint32_t target = q->stats.target_ms;
    q->stats.target_ms = desired >= target ? desired : target - 1;
}

bool xt_jitter_push(Jitter *q, JitterFrame f, uint32_t arrival)
{
    if (!f.data || !f.size) return false;
    ++q->stats.received;
    uint32_t id = key(q, f);
    if (q->playing && before(q, id, q->expected)) {
        ++q->stats.late_drop;
        return false;
    }
    /* An off-grid head would never match the advancing playout cursor. */
    if (q->timestamps && q->started) {
        uint32_t distance = before(q, id, q->expected) ? q->expected - id : id - q->expected;
        if (distance % XIAOTAI_MEDIA_FRAME_MS) return false;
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
    if (!q->started) {
        q->started = true;
        q->expected = id;
        q->base_ms = arrival;
    }
    if (pos < q->count) {
        ++q->stats.reordered;
        if (q->playing) adapt(q, f, arrival);
        if (!q->playing && !pos) q->expected = id;
    } else {
        if (q->playing || q->count) adapt(q, f, arrival);
        q->last_arrival = arrival;
        q->last_media = f.media_ms;
    }
    for (unsigned i = q->count; i > pos; --i) q->slots[i] = q->slots[i - 1];
    q->slots[pos] = f;
    ++q->count;
    return true;
}

JitterResult xt_jitter_pop(Jitter *q, uint32_t now, JitterFrame *out)
{
    if (!q->started || now - (q->base_ms + q->stats.target_ms) > INT32_MAX) return XT_JITTER_WAIT;
    q->playing = true;
    q->base_ms += XIAOTAI_MEDIA_FRAME_MS;
    uint32_t id = q->expected;
    q->expected = q->timestamps ? id + XIAOTAI_MEDIA_FRAME_MS : (uint16_t)(id + 1);
    if (!q->count || key(q, q->slots[0]) != id) {
        ++q->stats.underrun;
        return XT_JITTER_MISSING;
    }
    *out = q->slots[0];
    --q->count;
    for (unsigned i = 0; i < q->count; ++i) q->slots[i] = q->slots[i + 1];
    ++q->stats.played;
    return XT_JITTER_PLAY;
}

bool xt_alaw_slice(JitterFrame *cursor, JitterFrame *out)
{
    if (!cursor->data || !cursor->size) return false;
    *out = *cursor;
    if (out->size > XIAOTAI_MEDIA_NET_FRAME) out->size = XIAOTAI_MEDIA_NET_FRAME;
    cursor->data += out->size;
    cursor->size -= out->size;
    cursor->media_ms += out->size / 8;
    ++cursor->seq;
    return true;
}
