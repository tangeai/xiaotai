// SPDX-License-Identifier: MIT
#include "uart_tx_internal.h"
#include "byle_startup.h"
#include "xiaotai/port/mem.h"
#include <stddef.h>

enum { ETHERNET = 0xa1, MAX_BODY = 4096, MIN_PACED = 257, MAX_PACED = 384 };

static bool same(byle_tx_id_t a, byle_tx_id_t b)
{
    return a.generation == b.generation && a.offset == b.offset;
}

/* Peek only at committed bytes. The SDK can leave read_ptr exactly at end.
 * Offset is bounded by the queued count, so at most one wrap is possible. */
static uint8_t peek(const cbuffer_t *q, unsigned i)
{
    const unsigned tail = (unsigned)(q->end - q->read_ptr);
    return i < tail ? q->read_ptr[i] : q->begin[i - tail];
}

static uint16_t be16(const cbuffer_t *q, unsigned i)
{
    return (uint16_t)((peek(q, i) << 8) | peek(q, i + 1));
}

/* CRC-16/XMODEM over command and body. Never use the trailer as identity. */
static uint16_t checksum(const cbuffer_t *q, unsigned length)
{
    uint16_t crc = 0;
    for (unsigned i = 4; i < length - 2; ++i) {
        unsigned byte = (crc >> 8) ^ peek(q, i);
        byte ^= byte >> 4;
        crc = (uint16_t)((crc << 8) ^ (byte << 12) ^ (byte << 5) ^ byte);
    }
    return crc;
}

static int fault(byle_tx_t *tx)
{
    tx->failed = true;
    return BYLE_TX_FAULT;
}

__attribute__((noinline))
int byle_tx_read(byle_tx_t *tx, bool ready, uint32_t now_ms,
                 const byle_tx_mark_t *mark, byle_tx_chunk_t *out)
{
    if (!tx || !out || !tx->head.generation || !tx->ring || tx->failed) return BYLE_TX_FAULT;
    if (tx->in_flight) return BYLE_TX_BUSY;
    if (!ready) return BYLE_TX_IDLE;
    cbuffer_t *q = tx->ring;
    const unsigned queued = cbuf_get_data_len(q);
    if (queued > q->total_len || queued < tx->remaining) return fault(tx);
    if (!tx->remaining) {
        if (queued < 4) return BYLE_TX_IDLE;
        const unsigned body = be16(q, 2);
        const unsigned length = body + 6;
        if (be16(q, 0) != 0xaa55 || !body || body > MAX_BODY || length > q->total_len)
            return fault(tx);
        if (queued < length) return BYLE_TX_IDLE;

        /* Latching the frame length before a defer makes it one-shot even
         * if the tick expires before the millisecond clock advances. */
        tx->remaining = (uint16_t)length;
        const uint16_t crc = be16(q, length - 2);
        tx->valid_a1 = peek(q, 4) == ETHERNET && checksum(q, length) == crc;
        if (tx->valid_a1 && tx->seen && now_ms - tx->last_ms < 5 &&
            length >= MIN_PACED && length <= MAX_PACED && queued == length &&
            mark && same(tx->head, mark->id) && mark->length == length && mark->crc == crc &&
            now_ms - mark->sent_ms < 15 && now_ms - mark->queued_ms < 15 &&
            mark->queued_ms - mark->sent_ms < 15)
            return BYLE_TX_DEFER_ONE_TICK;
    }
    const unsigned n = tx->remaining < BYLE_TX_CHUNK ? tx->remaining : BYLE_TX_CHUNK;
    if (cbuf_read(q, out->data, n) != n) return fault(tx);
    out->id = tx->head;
    tx->in_flight = (uint8_t)n;
    return (int)n;
}

__attribute__((noinline))
bool byle_tx_finish(byle_tx_t *tx, byle_tx_id_t id, bool success, uint32_t edges, uint32_t now_ms)
{
    if (!tx || tx->failed || !tx->in_flight || !same(tx->head, id)) return false;
    if (!success || edges != 1) {
        /* The bytes have left the ring. Never rewind a producer-owned slot
         * or start another DMA into a possibly live buffer. */
        tx->failed = true;
        return false;
    }
    tx->remaining -= tx->in_flight;
    tx->head.offset += tx->in_flight;
    tx->in_flight = 0;
    if (!tx->remaining && tx->valid_a1) {
        tx->last_ms = now_ms;
        tx->seen = true;
    }
    return true;
}

/* Use the outgoing chunk for the synthetic frame's 250 zero payload
 * bytes. Do not stack another frame alongside the SDK ring. */
static __attribute__((noinline)) bool tx_check_frames(cbuffer_t *ring, byle_tx_chunk_t *out)
{
    uint8_t header[] = {0xaa, 0x55, 0, 1, ETHERNET, 0xa5, 0xcb,
                        0xaa, 0x55, 0, 251, ETHERNET};
    uint8_t trailer[] = {5, 0xf4};
    if (cbuf_write(ring, header, sizeof header) != sizeof header ||
        cbuf_write(ring, out->data, 125) != 125 ||
        cbuf_write(ring, out->data, 125) != 125 ||
        cbuf_write(ring, trailer, sizeof trailer) != sizeof trailer) return false;
    byle_tx_t tx = {.ring = ring, .head = {.generation = 1}};
    if (byle_tx_read(&tx, true, 0, NULL, out) != 7 ||
        !byle_tx_finish(&tx, out->id, true, 1, 0)) return false;
    const byle_tx_mark_t mark = {tx.head, 1, 1, 257, 0x05f4};
    if (byle_tx_read(&tx, true, 4, &mark, out) != BYLE_TX_DEFER_ONE_TICK ||
        cbuf_get_data_len(ring) != 257) return false;
    for (unsigned i = 0; i < 3; ++i) {
        if (byle_tx_read(&tx, true, 4, &mark, out) != (i == 2 ? 7 : 125) ||
            !byle_tx_finish(&tx, out->id, true, 1, 5 + i)) return false;
    }
    return tx.last_ms == 7 && !cbuf_get_data_len(ring);
}

/* Local queue only. Exercise the real cbuffer ABI without creating a
 * network task, touching UART hardware or publishing a link capability. */
__attribute__((noinline)) bool byle_uart_tx_check(void)
{
    /* Temporary storage keeps the individual BR28 frames under 256 B.
     * The transport itself allocates nothing. */
    enum { CAPACITY = 272 };
    uint8_t *storage = xiaotai_mem_alloc(XIAOTAI_MEM_INTERNAL, CAPACITY);
    if (!storage) return false;
    byle_tx_chunk_t out = {.data = {0}};
    cbuffer_t ring;
    cbuf_init(&ring, storage, CAPACITY);
    const bool ok = tx_check_frames(&ring, &out);
    xiaotai_mem_free(storage);
    return ok;
}
