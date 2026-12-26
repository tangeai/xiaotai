// SPDX-License-Identifier: MIT
/* The same slot pool the terminal runs, with deterministic frame ids and time. */
#include "../stream/audio_queue.h"
#include "xiaotai_audio_buffer.h"
#include <assert.h>
#include <stdio.h>
#include <pthread.h>
#include <sched.h>

static AudioQueue q;
static AudioBlock data[XIAOTAI_AI_PACKET_CAPACITY];

static bool push(unsigned seq, unsigned samples)
{
    AudioBlock *block = audio_reserve(&q, samples);
    if (!block) return false;
    block->stamp = seq;
    block->data[0] = (uint8_t)seq;
    audio_publish(&q, block);
    return true;
}

static void take(unsigned seq)
{
    AudioBlock *b = audio_take(&q);
    assert(b && b->stamp == seq && b->data[0] == (uint8_t)seq);
    audio_release(&q, b);
}

static void live(unsigned capacity)
{
    assert(audio_queue_reset(&q, capacity, capacity * 320, false));
    for (unsigned i = 0; i < capacity; ++i) assert(push(i, 320));
    AudioBlock *held = audio_take(&q);
    assert(held && held->stamp == 0);
    for (unsigned i = capacity; i < 4 * capacity; ++i) assert(push(i, 320));
    assert(held->stamp == 0 && held->data[0] == 0 && q.evicted == 3 * capacity);
    audio_release(&q, held);
    for (unsigned i = 3 * capacity + 1; i < 4 * capacity; ++i) take(i);
    assert(!audio_take(&q) && !q.samples && q.free_count == capacity);
}

/* Admit at most half of the pool. Neither fullness nor the sample budget
 * can reject a packet while the playback task borrows and returns slots. */
enum { PACKETS = 4096, WINDOW = 4 };
static atomic_uint consumed;

static void *play(void *unused)
{
    (void)unused;
    int64_t limit = xiaotai_time_us() + 10000000;
    for (unsigned i = 0; i < PACKETS; ++i) {
        AudioBlock *block;
        while (!(block = audio_take(&q))) {
            assert(xiaotai_time_us() < limit);
            sched_yield();
        }
        assert(block->stamp == i && block->data[0] == (uint8_t)i);
        audio_release(&q, block);
        atomic_store(&consumed, i + 1);
    }
    return NULL;
}

static void concurrent(void)
{
    assert(audio_queue_reset(&q, WINDOW * 2, WINDOW * 2 * 160, true));
    atomic_store(&consumed, 0);
    pthread_t task;
    assert(!pthread_create(&task, NULL, play, NULL));
    int64_t limit = xiaotai_time_us() + 10000000;
    for (unsigned i = 0; i < PACKETS; ++i) {
        while (i - atomic_load(&consumed) >= WINDOW) {
            assert(xiaotai_time_us() < limit);
            sched_yield();
        }
        assert(push(i, 160));
    }
    assert(!pthread_join(task, NULL));
    assert(!q.samples && !q.evicted && !q.rejected);
    for (unsigned i = 0; i < WINDOW * 2; ++i) assert(push(i, 160));
    for (unsigned i = 0; i < WINDOW * 2; ++i) take(i);
}

int main(void)
{
    assert(audio_queue_init(&q, data, XIAOTAI_AI_PACKET_CAPACITY));
    concurrent();
    live(XIAOTAI_LIVE_RX_SLOTS);
    live(XIAOTAI_UPLINK_SLOTS);
    /* A long arrival can need more than one old pending slot's duration. */
    assert(audio_queue_reset(&q, 8, 1280, false));
    for (unsigned i = 0; i < 4; ++i) assert(push(i, 320));
    assert(push(4, 640) && q.evicted == 2 && q.samples == 1280);
    take(2); take(3); take(4);
    assert(audio_queue_reset(&q, 64, 64 * 160, true));
    for (unsigned i = 0; i < 64; ++i) assert(push(i, 160));
    assert(!push(64, 160) && q.rejected == 1 && q.evicted == 0);
    for (unsigned i = 0; i < 64; ++i) take(i);
    assert(push(65, 160));
    assert(audio_queue_reset(&q, 8, 2560, false) && !audio_take(&q) && !q.samples);
    assert(!xiaotai_media_expired(79, UINT32_MAX - 79, 160));
    assert(xiaotai_media_expired(80, UINT32_MAX - 79, 160));
    xiaotai_audio_buffer_t gate;
    xiaotai_audio_buffer_reset(&gate);
    assert(!xiaotai_audio_buffer_ready(&gate, 1000, 20, 1000, 1000, false, false));
    assert(xiaotai_audio_buffer_ready(&gate, 1001, 20, 1000, 1000, true, false));
    assert(!xiaotai_audio_buffer_ready(&gate, 1021, 0, 0, 1021, true, false));
    assert(!gate.playing);
    audio_queue_deinit(&q);
    puts("terminal media: held slots, expiry, live replacement, ordered AI, short reply and reset passed");
    return 0;
}
