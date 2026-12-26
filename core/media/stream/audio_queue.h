// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai_media_policy.h"
#include "xiaotai/port/atomic.h"

/* One producer and one consumer. Only indices change hands. Once an
 * index is taken, neither a producer reclaim nor a reset may touch its
 * payload until the consumer returns it. Reset only between joined runs. */
enum { AUDIO_MAX = 1500 };
typedef struct {
    uint8_t data[AUDIO_MAX];
    unsigned size, format, ticket, stamp, samples;
    /* Downlink only. stamp is local arrival time, never the sender clock. */
    uint32_t media_ms, turn;
} AudioBlock;

/* A zero-timeout OS queue operation can fail on lock contention even
 * when there is space. Losing a returned index would shrink the pool.
 * Keep the free stack and pending FIFO under one short critical section.
 * No payload access, OS calls or eviction loops while holding it. */
typedef struct {
    xiaotai_critical_t lock;
    uint16_t *available, *pending;
    unsigned free_count, head, queued;
    unsigned slots;
    AudioBlock *blocks;
    atomic_uint samples, evicted, rejected;
    unsigned limit, capacity;
    xiaotai_queue_overflow_t policy;
} AudioQueue;

static inline bool audio_queue_init(AudioQueue *q, AudioBlock *blocks, unsigned count)
{
    if (!blocks || !count || count > UINT16_MAX) return false;
    q->available = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, 2 * count * sizeof(uint16_t));
    if (!q->available) return false;
    q->pending = q->available + count;
    xiaotai_critical_init(&q->lock);
    q->slots = count;
    q->blocks = blocks;
    return true;
}

static inline void audio_queue_deinit(AudioQueue *q)
{
    xiaotai_mem_free(q->available);
    q->available = q->pending = NULL;
}

static inline bool audio_queue_reset(AudioQueue *q, unsigned slots, unsigned max_samples, bool buffered)
{
    if (!slots || slots > q->slots || !max_samples) return false;
    q->free_count = slots;
    q->head = q->queued = 0;
    q->policy = xiaotai_media_overflow(buffered);
    q->limit = max_samples;
    q->capacity = slots;
    atomic_store(&q->samples, 0);
    atomic_store(&q->evicted, 0);
    atomic_store(&q->rejected, 0);
    for (unsigned i = 0; i < slots; ++i) q->available[i] = (uint16_t)(slots - 1 - i);
    return true;
}

static inline unsigned audio_pending(AudioQueue *q)
{
    xiaotai_critical_enter(&q->lock);
    unsigned count = q->queued;
    xiaotai_critical_exit(&q->lock);
    return count;
}

static inline AudioBlock *audio_take_locked(AudioQueue *q)
{
    if (!q->queued) return NULL;
    unsigned id = q->pending[q->head];
    if (++q->head == q->capacity) q->head = 0;
    --q->queued;
    return q->blocks + id;
}

static inline AudioBlock *audio_take(AudioQueue *q)
{
    xiaotai_critical_enter(&q->lock);
    AudioBlock *block = audio_take_locked(q);
    xiaotai_critical_exit(&q->lock);
    return block;
}

static inline void audio_release(AudioQueue *q, const AudioBlock *block)
{
    unsigned samples = block->samples;
    uint16_t id = (uint16_t)(block - q->blocks);
    xiaotai_critical_enter(&q->lock);
    atomic_fetch_sub(&q->samples, samples);
    q->available[q->free_count++] = id;
    xiaotai_critical_exit(&q->lock);
}

static inline AudioBlock *audio_reserve(AudioQueue *q, unsigned samples)
{
    if (samples <= q->limit) {
        for (unsigned n = 0; n <= q->capacity; ++n) {
            xiaotai_critical_enter(&q->lock);
            if (q->free_count && atomic_load(&q->samples) <= q->limit - samples) {
                unsigned id = q->available[--q->free_count];
                xiaotai_critical_exit(&q->lock);
                q->blocks[id].samples = samples;
                return q->blocks + id;
            }
            AudioBlock *old = q->policy == XIAOTAI_QUEUE_REPLACE_OLDEST ? audio_take_locked(q) : NULL;
            xiaotai_critical_exit(&q->lock);
            if (!old) break;
            audio_release(q, old);
            ++q->evicted;
        }
    }
    ++q->rejected;
    return NULL;
}

static inline void audio_publish(AudioQueue *q, AudioBlock *block)
{
    /* The exclusive reservation already guarantees one free FIFO position. */
    unsigned samples = block->samples;
    uint16_t id = (uint16_t)(block - q->blocks);
    xiaotai_critical_enter(&q->lock);
    unsigned tail = q->head + q->queued;
    if (tail >= q->capacity) tail -= q->capacity;
    q->pending[tail] = id;
    ++q->queued;
    atomic_fetch_add(&q->samples, samples);
    xiaotai_critical_exit(&q->lock);
}
