#ifndef XIAOTAI_DESKTOP_AI_AUDIO_QUEUE_H
#define XIAOTAI_DESKTOP_AI_AUDIO_QUEUE_H

#include "xiaotai_audio_buffer.h"
#include "xiaotai_audio_pause.h"
#include "xiaotai_media_policy.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum {
    DESKTOP_AI_AUDIO_MAX_BYTES = 1500,
    DESKTOP_AI_AUDIO_RATE_HZ = 16000,
    DESKTOP_AI_AUDIO_FRAME_SAMPLES = 320,
    DESKTOP_AI_OPUS_MAX_DECODE_SAMPLES = 1920, /* 120 ms @ 16 kHz */
};

typedef struct {
    uint32_t generation;
    uint32_t rx_ms;
    uint32_t media_ts_ms;
    uint16_t length;
    uint16_t duration_ms;
    uint8_t stream_id;
    uint8_t bytes[DESKTOP_AI_AUDIO_MAX_BYTES];
} desktop_ai_audio_packet_t;

typedef struct {
    desktop_ai_audio_packet_t packets[XIAOTAI_AI_PACKET_CAPACITY];
    unsigned head;
    unsigned count;
    uint32_t queued_ms;
    uint32_t overflow_count;
    xiaotai_audio_buffer_t playout;
    xiaotai_audio_pause_t pause;
    xiaotai_audio_pause_stats_t pause_stats;
    bool ended;
} desktop_ai_audio_queue_t;

/* RFC 6716 TOC packet duration in ms (clamped to valid Opus range 2.5-120 ms). */
static inline uint16_t desktop_ai_opus_packet_ms(const uint8_t *data, size_t length)
{
    if (!data || length == 0U) return 0U;
    const uint8_t toc = data[0];
    const unsigned config = (unsigned)(toc >> 3);
    unsigned frame_us = 20000U;
    if (config < 12U) {
        static const unsigned silk[4] = {10000U, 20000U, 40000U, 60000U};
        frame_us = silk[config & 3U];
    } else if (config < 16U) {
        frame_us = (config & 1U) ? 20000U : 10000U;
    } else {
        static const unsigned celt[4] = {2500U, 5000U, 10000U, 20000U};
        frame_us = celt[config & 3U];
    }
    unsigned frames = 1U;
    const unsigned code = toc & 3U;
    if (code == 1U || code == 2U) frames = 2U;
    else if (code == 3U) {
        if (length < 2U) return 0U;
        frames = (unsigned)(data[1] & 0x3fU);
        if (frames == 0U || frames > 48U) return 0U;
    }
    const unsigned total_us = frame_us * frames;
    if (total_us == 0U || total_us > 120000U) return 0U;
    return (uint16_t)((total_us + 999U) / 1000U);
}

static inline void desktop_ai_audio_reset(desktop_ai_audio_queue_t *queue)
{
    queue->head = 0U;
    queue->count = 0U;
    queue->queued_ms = 0U;
    queue->overflow_count = 0U;
    queue->ended = false;
    xiaotai_audio_buffer_reset(&queue->playout);
    xiaotai_audio_pause_reset(&queue->pause);
    queue->pause_stats = (xiaotai_audio_pause_stats_t){0};
}

static inline void desktop_ai_audio_begin_round(desktop_ai_audio_queue_t *queue)
{
    queue->ended = false;
    xiaotai_audio_buffer_begin_round(&queue->playout);
    xiaotai_audio_pause_reset(&queue->pause);
}

static inline bool desktop_ai_audio_push(desktop_ai_audio_queue_t *queue,
                                         uint32_t generation, uint32_t rx_ms,
                                         uint32_t media_ts_ms, uint8_t stream_id,
                                         const uint8_t *opus, size_t length)
{
    if (!opus || length == 0U || length > DESKTOP_AI_AUDIO_MAX_BYTES) return false;
    const uint16_t duration_ms = desktop_ai_opus_packet_ms(opus, length);
    if (duration_ms == 0U) return false;
    if (queue->count >= XIAOTAI_AI_PACKET_CAPACITY) {
        if (xiaotai_media_overflow(true) == XIAOTAI_QUEUE_REJECT_NEW) {
            ++queue->overflow_count;
            return false;
        }
    }
    desktop_ai_audio_packet_t *slot =
        &queue->packets[(queue->head + queue->count++) % XIAOTAI_AI_PACKET_CAPACITY];
    slot->generation = generation;
    slot->rx_ms = rx_ms;
    slot->media_ts_ms = media_ts_ms;
    slot->length = (uint16_t)length;
    slot->duration_ms = duration_ms;
    slot->stream_id = stream_id;
    memcpy(slot->bytes, opus, length);
    queue->queued_ms += duration_ms;
    return true;
}

static inline bool desktop_ai_audio_pop_ready(desktop_ai_audio_queue_t *queue,
                                              uint32_t generation,
                                              uint32_t now_ms,
                                              uint32_t playback_tail_ms,
                                              desktop_ai_audio_packet_t *out)
{
    /* Discard stale generation packets from the head before evaluating playout. */
    while (queue->count > 0U && queue->packets[queue->head].generation != generation) {
        const uint16_t d = queue->packets[queue->head].duration_ms;
        queue->queued_ms = queue->queued_ms > d ? queue->queued_ms - d : 0U;
        queue->head = (queue->head + 1U) % XIAOTAI_AI_PACKET_CAPACITY;
        --queue->count;
    }
    const uint32_t oldest_rx = queue->count > 0U ? queue->packets[queue->head].rx_ms : now_ms;
    const bool ready = xiaotai_audio_buffer_ready(
        &queue->playout, now_ms, queue->queued_ms, oldest_rx,
        playback_tail_ms, queue->ended,
        queue->count >= XIAOTAI_AI_PACKET_CAPACITY);
    if (!ready || queue->count == 0U) return false;
    *out = queue->packets[queue->head];
    queue->queued_ms = queue->queued_ms > out->duration_ms ?
                       queue->queued_ms - out->duration_ms : 0U;
    queue->head = (queue->head + 1U) % XIAOTAI_AI_PACKET_CAPACITY;
    --queue->count;
    return true;
}

#endif
