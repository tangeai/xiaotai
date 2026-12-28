// SPDX-License-Identifier: MIT
#pragma once

/* Include the BR28 bool typedef before stdbool.h. */
#ifdef XIAOTAI_BYLE_TX_SDK_HEADER
#include XIAOTAI_BYLE_TX_SDK_HEADER
#else
#include "generic/circular_buf.h"
#endif
#include <stdbool.h>
#include <stdint.h>

/* Private single-consumer BK7238 TX queue. Start at a frame boundary with a
 * fresh nonzero generation, zero offset and all other state zeroed. The
 * producer only appends. Drain DMA and reset the ring before reinitializing. */
typedef struct {
    uint64_t offset;
    uint32_t generation;
} byle_tx_id_t;

/* Optional immutable proof from a trusted producer, only after a qualified
 * datagram was fully committed at this exact byte position. Omit on contention
 * or ambiguity. Length and CRC alone never qualify traffic for pacing. */
typedef struct {
    byle_tx_id_t id;
    uint32_t sent_ms, queued_ms;
    uint16_t length, crc;
} byle_tx_mark_t;

typedef struct {
    byle_tx_id_t head;
    cbuffer_t *ring;
    uint32_t last_ms;
    uint16_t remaining;
    uint8_t in_flight;
    bool seen, valid_a1, failed;
} byle_tx_t;

enum {
    BYLE_TX_CHUNK = 125,
    BYLE_TX_FAULT = -3, BYLE_TX_BUSY = -2, BYLE_TX_DEFER_ONE_TICK = -1, BYLE_TX_IDLE = 0
};

typedef struct {
    byle_tx_id_t id;
    uint8_t data[BYLE_TX_CHUNK];
} byle_tx_chunk_t;

/* TX task only. Pass a fresh ready-line sample on every call. On DEFER leave
 * the head in place, yield one SDK tick outside any lock, repost and recheck
 * readiness. Only a positive count permits DMA. Keep the chunk until drained. */
int byle_tx_read(byle_tx_t *tx, bool ready, uint32_t now_ms,
                 const byle_tx_mark_t *mark, byle_tx_chunk_t *out);
/* Same task after the DMA wait. Report failure even when DMA did not start.
 * A failed transfer latches FAULT. A stale completion changes nothing. */
bool byle_tx_finish(byle_tx_t *tx, byle_tx_id_t id, bool success, uint32_t edges, uint32_t now_ms);
