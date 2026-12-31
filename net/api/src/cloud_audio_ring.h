// SPDX-License-Identifier: MIT
#pragma once
/* Private bounded ring buffer for uplink audio frames in cloud_rtc.c.
 * Absorbs short transport stalls (such as sending a large video frame)
 * without dropping 20 ms audio packets, while bounding queuing latency. */
#include "xiaotai/media_frame.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/rtc_backend.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { CLOUD_RTC_AUDIO_SLOTS = 8U };

typedef struct {
    xiaotai_rtc_frame_t frame;
    uint8_t *data;
    size_t size;
} CloudAudioSlot;

typedef struct {
    uint64_t ticket;
    bool producing, held, retired;
    uint8_t head;
    uint8_t tail;
    uint8_t count;
} CloudAudioRing;

static inline bool cloud_audio_ring_pending(xiaotai_critical_t *lock, const CloudAudioRing *q)
{
    xiaotai_critical_enter(lock);
    /* During hold only the controller may drain. A higher-priority owner
     * spinning here would prevent it from ever completing that discard. */
    const bool pending = !q->held && q->count > 0U;
    xiaotai_critical_exit(lock);
    return pending;
}

static inline bool cloud_audio_ring_try_produce(xiaotai_critical_t *lock, CloudAudioRing *q)
{
    bool ok = false;
    xiaotai_critical_enter(lock);
    if (!q->held && !q->retired && !q->producing && q->count < CLOUD_RTC_AUDIO_SLOTS) {
        q->producing = true;
        ok = true;
    }
    xiaotai_critical_exit(lock);
    return ok;
}

static inline void cloud_audio_ring_abort_produce(xiaotai_critical_t *lock, CloudAudioRing *q)
{
    xiaotai_critical_enter(lock);
    q->producing = false;
    xiaotai_critical_exit(lock);
}

static inline bool cloud_audio_ring_commit(xiaotai_critical_t *lock, CloudAudioRing *q,
                                           CloudAudioSlot *slots, const CloudAudioSlot *item)
{
    bool pushed = false;
    xiaotai_critical_enter(lock);
    if (!q->held && !q->retired && q->count < CLOUD_RTC_AUDIO_SLOTS) {
        slots[q->tail] = *item;
        q->tail = (uint8_t)((q->tail + 1U) % CLOUD_RTC_AUDIO_SLOTS);
        ++q->count;
        pushed = true;
    }
    q->producing = false;
    xiaotai_critical_exit(lock);
    return pushed;
}

static inline bool cloud_audio_ring_pop(xiaotai_critical_t *lock, CloudAudioRing *q,
                                        CloudAudioSlot *slots, CloudAudioSlot *out, uint64_t *ticket)
{
    bool ok = false;
    xiaotai_critical_enter(lock);
    /* Only a discard may pop during a hold. The sender snapshots the
     * revision with its loan, without growing every queue slot. */
    if (q->count > 0U && (!ticket || !q->held)) {
        if (ticket) *ticket = q->ticket;
        *out = slots[q->head];
        slots[q->head] = (CloudAudioSlot){.data = NULL};
        q->head = (uint8_t)((q->head + 1U) % CLOUD_RTC_AUDIO_SLOTS);
        --q->count;
        ok = true;
    }
    xiaotai_critical_exit(lock);
    return ok;
}

static inline void cloud_audio_ring_discard(xiaotai_critical_t *lock, CloudAudioRing *q,
                                            CloudAudioSlot *slots)
{
    CloudAudioSlot slot;
    while (cloud_audio_ring_pop(lock, q, slots, &slot, NULL)) {
        xiaotai_mem_free(slot.data);
    }
}

static inline void cloud_audio_ring_reset(xiaotai_critical_t *lock, CloudAudioRing *q,
                                          CloudAudioSlot *slots)
{
    cloud_audio_ring_discard(lock, q, slots);
    xiaotai_critical_enter(lock);
    *q = (CloudAudioRing){.ticket = 0};
    xiaotai_critical_exit(lock);
}

#ifdef LIVE_PUMP_INTERLEAVING_TEST
void live_pump_test_audio_window(unsigned phase);
void live_pump_test_held_pending(bool pending);
#endif

static inline xiaotai_frame_result_t cloud_audio_ring_push_copy(
    xiaotai_critical_t *lock, CloudAudioRing *q, CloudAudioSlot *slots,
    uint8_t stream, uint8_t codec, const xiaotai_media_frame_t *f, bool (*is_stopping)(void *), void *ctx)
{
    uint8_t *copy = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, f->size);
    if (!copy) {
        cloud_audio_ring_abort_produce(lock, q);
        return XIAOTAI_FRAME_FAILED;
    }
    memcpy(copy, f->data, f->size);
#ifdef LIVE_PUMP_INTERLEAVING_TEST
    live_pump_test_audio_window(1);
#endif
    if (is_stopping(ctx)) {
        cloud_audio_ring_abort_produce(lock, q);
        xiaotai_mem_free(copy);
        return XIAOTAI_FRAME_INACTIVE;
    }
    const CloudAudioSlot slot = {
        .frame = {.media = XIAOTAI_RTC_MEDIA_AUDIO, .stream = stream,
                  .key = f->key, .timestamp_ms = f->timestamp_ms, .codec = codec},
        .data = copy, .size = f->size,
    };
    if (!cloud_audio_ring_commit(lock, q, slots, &slot)) {
        xiaotai_mem_free(copy);
        return XIAOTAI_FRAME_AGAIN;
    }
    return XIAOTAI_FRAME_OK;
}

typedef struct {
    uint32_t ok, err;
    int last_sdk;
    int64_t next_summary;
} CloudAudioTxStats;

static inline void cloud_audio_tx_note(CloudAudioTxStats *st, uint8_t stream, xiaotai_err_t err, int detail,
                                       bool remote_sub, uint8_t remote_stream)
{
    if (err == XIAOTAI_OK) ++st->ok;
    else ++st->err;
    st->last_sdk = detail;
    const int64_t now = xiaotai_time_us();
    if (!st->next_summary) st->next_summary = now + 2000000LL;
    if (now >= st->next_summary) {
        st->next_summary = now + 2000000LL;
        XIAOTAI_LOGD("rtc",
                     "audio tx summary stream_id=%u tx_audio_ok=%u tx_audio_err=%u last_sdk=%d "
                     "remote_audio_sub=%d remote_stream=%u",
                     (unsigned)stream, (unsigned)st->ok, (unsigned)st->err,
                     st->last_sdk, remote_sub ? 1 : 0, (unsigned)remote_stream);
        st->ok = st->err = 0U;
    }
}
