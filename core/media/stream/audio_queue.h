// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/os.h"
#include "xiaotai_media_policy.h"
#include "xiaotai/port/atomic.h"

/* One producer and one consumer. The queues carry indices only. Once an
 * index is taken, neither a producer reclaim nor a reset may touch its
 * payload until the consumer returns it. Reset only between joined runs. */
enum { AUDIO_MAX = 1500 };
typedef struct {
    uint8_t data[AUDIO_MAX];
    unsigned size, format, ticket, stamp, samples;
    /* Downlink only. stamp is local arrival time, never the sender clock. */
    uint32_t media_ms, turn;
} AudioBlock;

typedef struct {
    xiaotai_queue_t available, pending;
    unsigned slots;
    AudioBlock *blocks;
    atomic_uint samples, evicted, rejected;
    unsigned limit, capacity;
    xiaotai_queue_overflow_t policy;
} AudioQueue;

static inline bool audio_queue_init(AudioQueue *q, AudioBlock *blocks, unsigned count)
{
    if (!count || count > UINT16_MAX) return false;
    q->slots = count;
    q->blocks = blocks;
    if (xiaotai_queue_init(&q->available, count, sizeof(uint16_t), XIAOTAI_MEM_INTERNAL))
        return false;
    if (!xiaotai_queue_init(&q->pending, count, sizeof(uint16_t), XIAOTAI_MEM_INTERNAL))
        return true;
    xiaotai_queue_deinit(&q->available);
    return false;
}

static inline void audio_queue_deinit(AudioQueue *q)
{
    xiaotai_queue_deinit(&q->pending);
    xiaotai_queue_deinit(&q->available);
}

static inline bool audio_queue_reset(AudioQueue *q, unsigned slots, unsigned max_samples, bool buffered)
{
    if (!slots || slots > q->slots || !max_samples) return false;
    xiaotai_queue_reset(&q->available);
    xiaotai_queue_reset(&q->pending);
    q->policy = xiaotai_media_overflow(buffered);
    q->limit = max_samples;
    q->capacity = slots;
    atomic_store(&q->samples, 0);
    atomic_store(&q->evicted, 0);
    atomic_store(&q->rejected, 0);
    for (unsigned i = 0; i < slots; ++i) {
        uint16_t id = (uint16_t)i;
        if (!xiaotai_queue_send(&q->available, &id, 0)) return false;
    }
    return true;
}

static inline AudioBlock *audio_take(AudioQueue *q)
{
    uint16_t id;
    return xiaotai_queue_receive(&q->pending, &id, 0) ? q->blocks + id : NULL;
}

static inline void audio_release(AudioQueue *q, const AudioBlock *block)
{
    uint16_t id = (uint16_t)(block - q->blocks);
    atomic_fetch_sub(&q->samples, block->samples);
    /* The index is owned by this caller, so its reserved space is free. */
    (void)xiaotai_queue_send(&q->available, &id, 0);
}

static inline AudioBlock *audio_reserve(AudioQueue *q, unsigned samples)
{
    if (samples <= q->limit) {
        for (unsigned n = 0; n <= q->capacity; ++n) {
            uint16_t id;
            if (atomic_load(&q->samples) <= q->limit - samples &&
                xiaotai_queue_receive(&q->available, &id, 0)) {
                q->blocks[id].samples = samples;
                return q->blocks + id;
            }
            if (q->policy != XIAOTAI_QUEUE_REPLACE_OLDEST) break;
            AudioBlock *old = audio_take(q);
            if (!old) break; /* The consumer owns the remaining audio. */
            audio_release(q, old);
            ++q->evicted;
        }
    }
    ++q->rejected;
    return NULL;
}

static inline bool audio_publish(AudioQueue *q, AudioBlock *block)
{
    uint16_t id = (uint16_t)(block - q->blocks);
    atomic_fetch_add(&q->samples, block->samples);
    if (xiaotai_queue_send(&q->pending, &id, 0)) return true;
    audio_release(q, block);
    ++q->rejected;
    return false;
}
