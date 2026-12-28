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
