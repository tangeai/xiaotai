// SPDX-License-Identifier: MIT
#pragma once

#include "cloud_audio.h"
#include "xiaotai/cloud_service.h"
#include "xiaotai/json_view.h"
#include "xiaotai/media_frame.h"
#include <string.h>

/* Selected only for the packet assistant. The two workers advance at
 * different speeds. Keep early audio in reservation order through
 * negotiation and an interrupt boundary. Never retain a backend loan.
 * This is staging before the bridge, not a second playout queue. */
enum { TURN_PACKETS = 256, TURN_BYTES = 128 * 1024, TURN_PACKET = 1500, TURN_BATCH = 8 };

typedef enum { TURN_OTHER, TURN_BEGIN, TURN_CUT, TURN_END, TURN_ROUND_END } TurnMethod;

typedef struct {
    unsigned head, count, offset, used;
    bool wait_begin, closed, admitted;
    uint32_t drops, end_word;
    uint16_t end_size;
    uint8_t end_data[XIAOTAI_CLOUD_SERVICE_RTC_COMMAND_MAX];
    int64_t retry_until;
    struct {
        uint32_t timestamp_ms;
        uint16_t length;
        uint8_t stream, codec;
    } packets[TURN_PACKETS];
    uint8_t wrapped[TURN_PACKET], bytes[TURN_BYTES];
} CloudTurn;

static inline TurnMethod turn_method(uint32_t word, const uint8_t *data, size_t size)
{
    if (!data || !size || (((word >> 1) & 0x7fffU) != 0x2100U && (word & 0xfffeU) != 0x2100U)) return TURN_OTHER;
    /* Match cloud_ai_read on the exact wire length. Trimming arbitrary
     * control bytes would retire a run the business decoder keeps open. */
    xiaotai_json_view_t root, method;
    size_t count = 0;
    if (xiaotai_json_view_parse((const char *)data, size, &count, &root) || count > 96 ||
        root.type != XIAOTAI_JSON_OBJECT || !xiaotai_json_view_get(&root, "method", &method) ||
        method.type != XIAOTAI_JSON_STRING)
        return TURN_OTHER;
    if (xiaotai_json_view_equals(&method, "interrupt")) return TURN_CUT;
    if (xiaotai_json_view_equals(&method, "round_start")) return TURN_BEGIN;
    if (xiaotai_json_view_equals(&method, "round_end")) return TURN_ROUND_END;
    if (xiaotai_json_view_equals(&method, "end_session")) return TURN_END;
    return TURN_OTHER;
}

static inline void turn_discard(CloudTurn *q)
{
    if (q->used) memset(q->bytes, 0, sizeof q->bytes);
    q->offset = q->head = q->used = q->count = 0;
    q->wait_begin = true;
    q->admitted = false;
    q->retry_until = 0;
}

/* Serialize a terminal control behind the last accepted packet. Any
 * notification received after it belongs to a retired transport. */
static inline bool turn_apply(CloudTurn *q, TurnMethod method, uint32_t word, const uint8_t *data, size_t size, bool *fence)
{
    *fence = false;
    if (q->closed) return false;
    if (!size || !data || size > sizeof q->end_data) return true; /* normal validation path */
    switch (method) {
    case TURN_END:
        q->closed = true;
        q->end_word = word;
        q->end_size = (uint16_t)size;
        memcpy(q->end_data, data, size);
        return false;
    case TURN_CUT:
        turn_discard(q);
        break;
    case TURN_BEGIN:
        *fence = q->wait_begin;
        q->wait_begin = false;
        break;
    default:
        break;
    }
    return true;
}

static inline bool turn_note(CloudTurn *q, uint32_t word, const uint8_t *data, size_t size, bool *fence)
{
    return turn_apply(q, turn_method(word, data, size), word, data, size, fence);
}

static inline void turn_hold(CloudTurn *q, const xiaotai_media_frame_t *f, uint8_t stream, uint8_t codec)
{
    if (f->key || !f->data || !f->size || f->size > TURN_PACKET || q->count == TURN_PACKETS ||
        f->size > TURN_BYTES - q->used) {
        ++q->drops;
        return;
    }
    const unsigned pos = (q->offset + q->used) % TURN_BYTES;
    const unsigned n = (unsigned)f->size, first = n < TURN_BYTES - pos ? n : TURN_BYTES - pos;
    memcpy(q->bytes + pos, f->data, first);
    if (first < n) memcpy(q->bytes, f->data + first, n - first);
    const unsigned i = (q->head + q->count) % TURN_PACKETS;
    q->packets[i].timestamp_ms = f->timestamp_ms;
    q->packets[i].stream = stream;
    q->packets[i].codec = codec;
    q->packets[i].length = (uint16_t)n;
    ++q->count;
    q->used += n;
}

/* The sink is synchronous. Once playback has started, a full sink must
 * not delay later control messages or cause the session to disconnect. */
static inline void turn_submit(CloudTurn *q, uint64_t generation, xiaotai_frame_sink_t submit, int64_t now,
                               uint8_t stream, xiaotai_audio_downlink_t down)
{
    for (unsigned i = 0; i < TURN_BATCH && q->count; ++i) {
        unsigned n = q->packets[q->head].length;
        unsigned first = n < TURN_BYTES - q->offset ? n : TURN_BYTES - q->offset;
        const uint8_t *data = q->bytes + q->offset;
        if (first < n) {
            memcpy(q->wrapped, data, first);
            memcpy(q->wrapped + first, q->bytes, n - first);
            data = q->wrapped;
        }
        /* An explicit binding or subscription may differ from the preliminary
         * stream and codec observed while connect_service was still running. */
        xiaotai_media_frame_t f = {.data = data, .size = n, .timestamp_ms = q->packets[q->head].timestamp_ms};
        const bool accept =
            submit && q->packets[q->head].stream == stream && cloud_audio_down(down, q->packets[q->head].codec, &f);
        const xiaotai_frame_result_t rc = accept ? submit(generation, &f) : XIAOTAI_FRAME_INACTIVE;
        if (first < n) memset(q->wrapped, 0, n);
        if (rc == XIAOTAI_FRAME_AGAIN && !q->admitted) {
            if (!q->retry_until) q->retry_until = now + 1000000;
            if (now < q->retry_until) break;
        }
        if (rc == XIAOTAI_FRAME_OK)
            q->admitted = true;
        else
            ++q->drops;
        memset(q->bytes + q->offset, 0, first);
        if (first < n) memset(q->bytes, 0, n - first);
        q->head = (q->head + 1) % TURN_PACKETS;
        q->offset = (q->offset + n) % TURN_BYTES;
        q->used -= n;
        --q->count;
    }
}
