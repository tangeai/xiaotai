// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { XT_ALAW_FRAME_MAX = 320, XT_ALAW_PACKET_MAX = 8192 };

typedef struct {
    uint8_t tail[XT_ALAW_FRAME_MAX];
    size_t frame, used;
    uint32_t next_ms;
    unsigned remainder;
} AlawFramer;

/* Single owner, synchronous sink. Bytes are borrowed only during the call.
 * Return false to stop immediately. Reset before resuming after a sink failure.
 * Count successful calls in context if partial delivery matters. */
typedef bool (*AlawSink)(void *context, const uint8_t *bytes, size_t size, uint32_t ms);

/* 8 kHz mono, one byte per sample. Reset starts a continuous stream and drops
 * any pending tail. For independent packets reset to each packet's timestamp,
 * push once (1..8192 bytes), then flush the short final slice without padding. */
bool xt_alaw_reset(AlawFramer *f, size_t frame, uint32_t start_ms);
bool xt_alaw_push(AlawFramer *f, const uint8_t *bytes, size_t size, AlawSink sink, void *context);
bool xt_alaw_flush(AlawFramer *f, AlawSink sink, void *context);

/* Independent packets have no carry. Borrow the final short slice directly
 * instead of reserving a streaming tail on the receiver's stack. */
static inline bool xt_alaw_packet(const uint8_t *bytes, size_t size, size_t frame, uint32_t start_ms,
                                  AlawSink sink, void *context)
{
    if (!bytes || !size || size > XT_ALAW_PACKET_MAX || !frame || frame > XT_ALAW_FRAME_MAX || !sink)
        return false;
    for (size_t offset = 0; offset < size; offset += frame) {
        size_t n = size - offset;
        if (!sink(context, bytes + offset, n < frame ? n : frame, start_ms + (uint32_t)(offset / 8)))
            return false;
    }
    return true;
}
