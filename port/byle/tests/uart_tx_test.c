// SPDX-License-Identifier: MIT
#include "uart_tx_internal.h"
#include "byle_startup.h"
#include "xiaotai/port/mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "failed at line %d\n", __LINE__); abort(); } } while (0)

static bool short_read, low_memory;
static void *scratch;
void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    CHECK(!scratch && kind == XIAOTAI_MEM_INTERNAL && size == 272);
    if (low_memory) return NULL;
    return scratch = malloc(size);
}

void xiaotai_mem_free(void *ptr)
{
    CHECK(scratch && ptr == scratch);
    free(scratch);
    scratch = NULL;
}

void cbuf_init(cbuffer_t *q, void *data, uint32_t size)
{
    *q = (cbuffer_t){data, (uint8_t *)data + size, data, size, 0};
}
uint32_t cbuf_get_data_len(cbuffer_t *q) { return q->data_len; }
uint32_t cbuf_write(cbuffer_t *q, void *src, uint32_t n)
{
    CHECK(n <= q->total_len - q->data_len);
    for (uint32_t i = 0; i < n; ++i)
        q->begin[(q->read_ptr - q->begin + q->data_len++) % q->total_len] = ((uint8_t *)src)[i];
    return n;
}
uint32_t cbuf_read(cbuffer_t *q, void *dst, uint32_t n)
{
    CHECK(n && n <= q->data_len && n <= BYLE_TX_CHUNK);
    if (short_read) --n;
    for (uint32_t i = 0; i < n; ++i) {
        if (q->read_ptr == q->end) q->read_ptr = q->begin;
        ((uint8_t *)dst)[i] = *q->read_ptr++;
    }
    q->data_len -= n;
    return n;
}

static uint8_t storage[1536], frame[385];
static cbuffer_t q;
static byle_tx_t tx;
static byle_tx_mark_t mark;
static byle_tx_chunk_t chunk;

static void start(unsigned n, uint8_t cmd, unsigned at)
{
    cbuf_init(&q, storage, sizeof storage);
    q.read_ptr += at;
    tx = (byle_tx_t){.ring = &q, .head = {.generation = 5}, .seen = true, .last_ms = 96};
    frame[0] = 0xaa;
    frame[1] = 0x55;
    frame[2] = (uint8_t)((n - 6) >> 8);
    frame[3] = (uint8_t)(n - 6);
    frame[4] = cmd;
    uint16_t crc = 0;
    for (unsigned i = 4; i < n - 2; ++i) {
        if (i > 4) frame[i] = (uint8_t)i;
        crc ^= (uint16_t)(frame[i] << 8);
        for (int j = 0; j < 8; ++j) crc = (uint16_t)((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    frame[n - 2] = (uint8_t)(crc >> 8);
    frame[n - 1] = (uint8_t)crc;
    mark = (byle_tx_mark_t){tx.head, 86, 86, (uint16_t)n, crc};
    CHECK(cbuf_write(&q, frame, n) == n);
}

static int step(void) { return byle_tx_read(&tx, true, 100, &mark, &chunk); }

static void bypass(void)
{
    start(257, 0xa1, 0); tx.seen = false; CHECK(step() == 125);
    start(257, 0xa1, 0); tx.last_ms = 95; CHECK(step() == 125);
    start(257, 0xa1, 0); mark.sent_ms--; CHECK(step() == 125);
    start(257, 0xa1, 0); mark.queued_ms--; CHECK(step() == 125);
    start(257, 0xa1, 0); mark.sent_ms++; CHECK(step() == 125);
    start(257, 0xa1, 0); mark.queued_ms = 101; CHECK(step() == 125);
    start(257, 0xa1, 0); mark.id.generation--; CHECK(step() == 125);
    start(257, 0xa1, 0); mark.id.offset++; CHECK(step() == 125);
    start(257, 0xa1, 0); mark.crc++; CHECK(step() == 125);
    start(257, 0xa1, 0); mark.length--; CHECK(step() == 125);
    start(257, 0xa1, 0); CHECK(byle_tx_read(&tx, true, 100, NULL, &chunk) == 125);
    start(257, 0xa1, 0); CHECK(cbuf_write(&q, frame, 1) == 1 && step() == 125);
    start(257, 0xa1, 0); CHECK(cbuf_write(&q, frame, 385) == 385);
    CHECK(cbuf_write(&q, frame, 385) == 385 && q.data_len > 1024 && step() == 125);
    start(256, 0xa1, 0); CHECK(step() == 125);
    start(385, 0xa1, 0); CHECK(step() == 125);
    start(257, 0xa2, 0); CHECK(step() == 125);
    start(257, 0xa1, 0); storage[8] ^= 1; CHECK(step() == 125);
    CHECK(byle_tx_finish(&tx, chunk.id, true, 1, 111));
    CHECK(step() == 125 && byle_tx_finish(&tx, chunk.id, true, 1, 112));
    CHECK(step() == 7 && byle_tx_finish(&tx, chunk.id, true, 1, 113) && tx.last_ms == 96);
}

static void wrapped_frame(unsigned at)
{
    start(257, 0xa1, at);
    uint8_t *head = q.read_ptr;
    CHECK(step() == BYLE_TX_DEFER_ONE_TICK && q.read_ptr == head && q.data_len == 257);
    CHECK(byle_tx_read(&tx, false, 100, &mark, &chunk) == BYLE_TX_IDLE && q.read_ptr == head);
    CHECK(cbuf_write(&q, frame, 1) == 1);
    for (unsigned i = 0; i < 257; i += 125) {
        const int n = step();
        CHECK(n == (i == 250 ? 7 : 125) && !memcmp(chunk.data, frame + i, (size_t)n));
        CHECK(chunk.id.offset == i && step() == BYLE_TX_BUSY);
        CHECK(tx.last_ms == 96 && byle_tx_finish(&tx, chunk.id, true, 1, 104));
    }
    CHECK(tx.head.offset == 257 && tx.last_ms == 104 && q.data_len == 1);
    CHECK(step() == BYLE_TX_IDLE && q.data_len == 1);
}

static void failures(void)
{
    for (unsigned i = 0; i < 3; ++i) {
        start(7, 0xa1, 0);
        CHECK(step() == 7);
        byle_tx_id_t stale = chunk.id;
        stale.generation--;
        CHECK(!byle_tx_finish(&tx, stale, true, 1, 100) && step() == BYLE_TX_BUSY);
        stale = chunk.id;
        stale.offset++;
        CHECK(!byle_tx_finish(&tx, stale, true, 1, 100) && step() == BYLE_TX_BUSY);
        CHECK(!byle_tx_finish(&tx, chunk.id, i != 1, i, 101));
        CHECK(tx.last_ms == 96 && step() == BYLE_TX_FAULT);
    }
    start(257, 0xa1, 0);
    short_read = true;
    CHECK(step() == BYLE_TX_DEFER_ONE_TICK && step() == BYLE_TX_FAULT);
    short_read = false;
    CHECK(step() == BYLE_TX_FAULT);
    start(257, 0xa1, 0);
    q.data_len--;
    CHECK(step() == BYLE_TX_IDLE && q.read_ptr == storage);
    q.data_len++;
    storage[0] = 0;
    CHECK(step() == BYLE_TX_FAULT && q.read_ptr == storage);
    start(7, 0xa1, 0);
    storage[3] = 0;
    CHECK(step() == BYLE_TX_FAULT && q.data_len == 7);
    start(257, 0xa1, 0);
    CHECK(step() == BYLE_TX_DEFER_ONE_TICK);
    q.data_len--;
    CHECK(step() == BYLE_TX_FAULT && q.read_ptr == storage);
    start(257, 0xa1, 0);
    tx.head.generation = 0;
    CHECK(step() == BYLE_TX_FAULT && q.data_len == 257);
    start(7, 0xa2, 0);
    CHECK(cbuf_write(&q, frame, 7) == 7);
    CHECK(step() == 7 && byle_tx_finish(&tx, chunk.id, true, 1, 100) && tx.last_ms == 96);
    CHECK(q.data_len == 7 && !byle_tx_finish(&tx, chunk.id, true, 1, 101));
    CHECK(step() == 7 && byle_tx_finish(&tx, chunk.id, true, 1, 102));
}

int main(void)
{
    low_memory = true;
    CHECK(!byle_uart_tx_check() && !scratch);
    low_memory = false;
    short_read = true;
    CHECK(!byle_uart_tx_check() && !scratch);
    short_read = false;
    CHECK(byle_uart_tx_check() && !scratch);
    bypass();
    for (unsigned i = 0; i <= 257; ++i) wrapped_frame(sizeof storage - i);
    start(384, 0xa1, 0);
    tx.last_ms = UINT32_MAX - 2;
    mark.sent_ms = mark.queued_ms = UINT32_MAX - 12;
    CHECK(byle_tx_read(&tx, true, 1, &mark, &chunk) == BYLE_TX_DEFER_ONE_TICK);
    CHECK(byle_tx_read(&tx, true, 1, &mark, &chunk) == 125);
    failures();
    return 0;
}
