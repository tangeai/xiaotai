#ifndef XIAOTAI_DESKTOP_CALL_AUDIO_QUEUE_H
#define XIAOTAI_DESKTOP_CALL_AUDIO_QUEUE_H

#include "xiaotai_media_policy.h"
#include <string.h>

enum { DESKTOP_CALL_AUDIO_SAMPLES = 160 };

typedef struct {
    uint32_t received_at, generation;
    bool wide;
    uint8_t bytes[2 * DESKTOP_CALL_AUDIO_SAMPLES];
} desktop_audio_packet_t;

typedef struct {
    desktop_audio_packet_t packets[XIAOTAI_LIVE_RX_SLOTS];
    unsigned head, count;
} desktop_call_audio_queue_t;

static inline void desktop_call_audio_block(desktop_call_audio_queue_t *queue,
    uint32_t generation, uint32_t now_ms, const uint8_t *pcm_alaw, bool wide)
{
    if (queue->count == XIAOTAI_LIVE_RX_SLOTS) {
        if (xiaotai_media_overflow(false) != XIAOTAI_QUEUE_REPLACE_OLDEST) return;
        queue->head = (queue->head + 1) % XIAOTAI_LIVE_RX_SLOTS;
        --queue->count;
    }
    desktop_audio_packet_t *packet = &queue->packets[(queue->head + queue->count++) % XIAOTAI_LIVE_RX_SLOTS];
    packet->generation = generation;
    packet->received_at = now_ms;
    packet->wide = wide;
    memcpy(packet->bytes, pcm_alaw, wide ? sizeof(packet->bytes) : DESKTOP_CALL_AUDIO_SAMPLES);
}

static inline void desktop_call_audio_push(desktop_call_audio_queue_t *queue,
    uint32_t generation, uint32_t now_ms, const uint8_t pcm_alaw[DESKTOP_CALL_AUDIO_SAMPLES])
{
    desktop_call_audio_block(queue, generation, now_ms, pcm_alaw, false);
}

/* Preserve the original arrival time and live queue budget for both
 * halves of a 40 ms packet. Reject incomplete A-law blocks atomically. */
static inline bool desktop_call_audio_receive(desktop_call_audio_queue_t *queue,
    uint32_t generation, uint32_t now_ms, const uint8_t *bytes, size_t length)
{
    if (!bytes || (length != DESKTOP_CALL_AUDIO_SAMPLES && length != 2 * DESKTOP_CALL_AUDIO_SAMPLES))
        return false;
    for (size_t offset = 0; offset < length; offset += DESKTOP_CALL_AUDIO_SAMPLES)
        desktop_call_audio_push(queue, generation, now_ms, bytes + offset);
    return true;
}

static inline bool desktop_call_audio_pop(desktop_call_audio_queue_t *queue,
    uint32_t generation, uint32_t now_ms, desktop_audio_packet_t *packet)
{
    while (queue->count) {
        const desktop_audio_packet_t *pending = &queue->packets[queue->head];
        queue->head = (queue->head + 1) % XIAOTAI_LIVE_RX_SLOTS;
        --queue->count;
        if (pending->generation == generation &&
            !xiaotai_media_expired(now_ms, pending->received_at, XIAOTAI_LIVE_RX_MS)) {
            *packet = *pending;
            return true;
        }
    }
    return false;
}

#endif
