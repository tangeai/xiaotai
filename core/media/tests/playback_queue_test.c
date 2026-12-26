// SPDX-License-Identifier: MIT
/* Issue #422: burst playback used to reserve 20 s (320000 bytes) on every
 * board, so a board without external RAM could never start an AI conversation.
 * The reservation follows xiaotai_mem_has_external(): 20 s with external RAM,
 * 400 ms without. Every accepted block must still play whole and in order. */
#include "xiaotai/board_ops.h"
#include "xiaotai/media.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

enum {
    PACKET = 160, /* 20 ms of PCMA, the usual downlink block */
    BURST_EXTERNAL = XIAOTAI_PCMA_RATE_HZ * 20,
    BURST_INTERNAL = XIAOTAI_PCMA_RATE_HZ * 400 / 1000,
    /* Largest block an internal-only board can still offer: Xmini C3 links with
     * 140396 bytes left, before task stacks and Wi-Fi. */
    INTERNAL_BLOCK_MAX = 140396,
    PLAYED_MAX = 2 * (BURST_EXTERNAL + 4 * XIAOTAI_PCMA_DOWN_MAX),
};

static atomic_bool external_ram;
static atomic_size_t largest_bulk;
static xiaotai_signal_t entered, resume;
static atomic_bool hold;
static size_t pause_at;
static bool fail_padding;
static bool unpaced;
static int16_t played[PLAYED_MAX], expected[PLAYED_MAX];
static atomic_size_t played_count;
static size_t expected_count;

bool __wrap_xiaotai_mem_has_external(void) { return atomic_load(&external_ram); }

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    if (kind == XIAOTAI_MEM_BULK && size > atomic_load(&largest_bulk)) atomic_store(&largest_bulk, size);
    if (!atomic_load(&external_ram) && size > INTERNAL_BLOCK_MAX) return NULL;
    return __real_xiaotai_mem_alloc(kind, size);
}

static xiaotai_err_t ok_part(void *p) { (void)p; return XIAOTAI_OK; }
static xiaotai_err_t set_volume(void *p, uint8_t v) { (void)p; (void)v; return XIAOTAI_OK; }
static xiaotai_err_t play(void *p, void *data, size_t bytes)
{
    (void)p;
    const size_t at = atomic_load(&played_count), n = bytes / sizeof(int16_t);
    if (pause_at) xiaotai_delay_ms(1);
    if (at == pause_at && atomic_exchange(&hold, false)) {
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
        if (fail_padding) {
            for (size_t i = 0; i < n; ++i) assert(!((int16_t *)data)[i]);
            return XIAOTAI_ERR_TIMEOUT;
        }
    }
    assert(at + n <= PLAYED_MAX);
    memcpy(played + at, data, bytes);
    atomic_store(&played_count, at + n);
    return XIAOTAI_OK;
}

static const xiaotai_audio_output_t *board_out(void *p, size_t i)
{
    (void)p;
    static xiaotai_audio_output_t speaker = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 160},
        .open = ok_part,
        .close = ok_part,
        .write = play,
        .set_volume = set_volume,
    };
    speaker.info.flags = unpaced ? 0 : XIAOTAI_AUDIO_OUTPUT_PACED;
    return i ? NULL : &speaker;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_output = board_out};
    return &board;
}

static const xiaotai_media_config_t playback = {.decode_audio = true, .playback = true};

/* Bytes the queue takes from BULK: the only other BULK block of a playback-only
 * session is one speaker block, far smaller than any queue. */
static size_t queue_bytes(uint64_t generation, xiaotai_playback_policy_t policy)
{
    atomic_store(&largest_bulk, 0);
    assert(xiaotai_media_prepare_profile(generation, &playback, policy, XIAOTAI_H264_LIVE) == XIAOTAI_MEDIA_OK);
    return atomic_load(&largest_bulk);
}

static xiaotai_media_bridge_t reference;
static atomic_uint played_clipped;

bool __real_xiaotai_media_bridge_close(xiaotai_media_bridge_t *bridge);
bool __wrap_xiaotai_media_bridge_close(xiaotai_media_bridge_t *bridge)
{
    const bool closed = __real_xiaotai_media_bridge_close(bridge);
    if (closed && bridge != &reference) played_clipped = bridge->stats.clipped;
    return closed;
}

/* Submits one block with its own content. An accepted block is also decoded by
 * the reference bridge, so expected[] holds exactly what has to be heard. */
static xiaotai_frame_result_t submit(uint64_t generation, unsigned index, size_t size)
{
    uint8_t data[XIAOTAI_PCMA_DOWN_MAX];
    assert(size <= sizeof data);
    for (size_t i = 0; i < size; i++)
        data[i] = (uint8_t)(index * 37U + (index >> 8) * 11U + i * 5U);
    const xiaotai_media_frame_t frame = {.data = data, .size = size, .format = XIAOTAI_FRAME_PCMA};
    const xiaotai_frame_result_t result = xiaotai_media_submit(generation, &frame);
    if (result == XIAOTAI_FRAME_OK) {
        size_t n = 0;
        assert(expected_count + 2U * size <= PLAYED_MAX);
        assert(xiaotai_media_bridge_downlink(&reference, data, size, expected + expected_count, 2U * size, &n) ==
               XIAOTAI_OK);
        expected_count += n;
    }
    return result;
}

static void wait_played(void)
{
    const int64_t deadline = xiaotai_time_us() + 10000000;
    while (atomic_load(&played_count) < expected_count) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
}

/* The speaker is stuck in its first write, so nothing leaves the queue while a
 * burst arrives. That is the platform sending the start of an answer at once. */
static void burst(uint64_t generation, bool external, size_t capacity, size_t block)
{
    atomic_store(&external_ram, external);
    atomic_store(&played_count, 0);
    expected_count = 0;
    xiaotai_media_bridge_init(&reference);
    assert(xiaotai_media_bridge_open(&reference) == XIAOTAI_OK);

    assert(queue_bytes(generation, XIAOTAI_PLAYBACK_BURST) == capacity * sizeof(uint16_t));
    assert(xiaotai_media_start(generation) == XIAOTAI_MEDIA_OK);
    atomic_store(&hold, true);
    unsigned index = 0;
    assert(submit(generation, index++, block) == XIAOTAI_FRAME_OK);
    assert(xiaotai_signal_take(&entered, 3000));

    /* The write position starts one block in, so filling up also wraps. */
    size_t room = capacity;
    for (; room >= block; room -= block)
        assert(submit(generation, index++, block) == XIAOTAI_FRAME_OK);
    /* Refused blocks must not be heard, not even the part that would fit. A
     * block of exactly the room left still goes in. */
    assert(submit(generation, index++, block) == XIAOTAI_FRAME_AGAIN);
    if (room) {
        assert(submit(generation, index++, room + 1) == XIAOTAI_FRAME_AGAIN);
        assert(submit(generation, index++, room) == XIAOTAI_FRAME_OK);
    }
    assert(submit(generation, index++, 1) == XIAOTAI_FRAME_AGAIN);
    xiaotai_signal_give(&resume);
    wait_played();

    /* A drained queue takes blocks again. */
    assert(submit(generation, index++, block) == XIAOTAI_FRAME_OK);
    wait_played();
    assert(xiaotai_media_stop(generation, 1000) == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&played_count) == expected_count);
    assert(!memcmp(played, expected, expected_count * sizeof *played));
    assert(xiaotai_media_bridge_close(&reference));
}

/* Only a flush can make space: the first device write is still blocked.
 * Submit the first new packet before letting that write return. */
static void *refill(void *arg)
{
    uint64_t g = *(uint64_t *)arg;
    xiaotai_frame_result_t result;
    do {
        result = submit(g, 91, PACKET);
        if (result == XIAOTAI_FRAME_AGAIN) xiaotai_delay_ms(1);
    } while (result == XIAOTAI_FRAME_AGAIN);
    assert(result == XIAOTAI_FRAME_OK);
    xiaotai_signal_give(&resume);
    return NULL;
}

static void interrupt_playback(uint64_t g, xiaotai_playback_policy_t policy)
{
    atomic_store(&played_count, 0);
    expected_count = 0;
    xiaotai_media_bridge_init(&reference);
    assert(!xiaotai_media_bridge_open(&reference));
    unpaced = policy == XIAOTAI_PLAYBACK_CONTINUOUS;
    assert(queue_bytes(g, policy));
    assert(xiaotai_media_flush_playback(g) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_start(g));
    assert(!xiaotai_media_flush_playback(g));
    atomic_store(&hold, true);
    assert(submit(g, 1, PACKET) == XIAOTAI_FRAME_OK);
    assert(xiaotai_signal_take(&entered, 3000));
    xiaotai_frame_result_t result;
    do {
        result = submit(g, 2, PACKET);
    } while (result == XIAOTAI_FRAME_OK);
    assert(result == XIAOTAI_FRAME_AGAIN);
    assert(xiaotai_media_flush_playback(g + 1) == XIAOTAI_MEDIA_STATE);
    assert(submit(g, 3, PACKET) == XIAOTAI_FRAME_AGAIN);

    expected_count = 160; /* Only the first hardware write survives. */
    assert(xiaotai_media_bridge_close(&reference));
    assert(!xiaotai_media_bridge_open(&reference));
    pthread_t producer;
    assert(!pthread_create(&producer, NULL, refill, &g));
    assert(!xiaotai_media_flush_playback(g));
    assert(!pthread_join(producer, NULL));
    if (policy == XIAOTAI_PLAYBACK_CONTINUOUS) {
        xiaotai_delay_ms(30); /* Re-prime instead of playing or padding. */
        assert(atomic_load(&played_count) == 160);
    }
    wait_played();
    xiaotai_media_diagnostics_t diag;
    assert(!xiaotai_media_get_diagnostics(g, &diag) && !diag.audio_drops);
    assert(!xiaotai_media_stop(g, 1000));
    unpaced = false;
    if (policy == XIAOTAI_PLAYBACK_CONTINUOUS) {
        for (size_t i = expected_count; i < atomic_load(&played_count); ++i) assert(!played[i]);
    } else {
        assert(atomic_load(&played_count) == expected_count);
    }
    assert(!memcmp(played, expected, expected_count * sizeof *played));
    assert(xiaotai_media_bridge_close(&reference));
    assert(xiaotai_media_flush_playback(g) == XIAOTAI_MEDIA_STATE);
}

/* Stop inside the last device write before recovery. The next packet is
 * queued before that write returns, so no extra padding can slip in. */
static void recover(uint64_t g, unsigned gaps, bool fail_first)
{
    enum { PRIME_PACKETS = 16, FRAME = 2 * PACKET, LOUD = PRIME_PACKETS * FRAME };
    atomic_store(&played_count, 0);
    pause_at = fail_first ? LOUD : LOUD + gaps * FRAME - PACKET;
    fail_padding = fail_first;
    played_clipped = 0;
    atomic_store(&hold, true);
    xiaotai_media_bridge_init(&reference);
    assert(!xiaotai_media_bridge_open(&reference));
    assert(queue_bytes(g, XIAOTAI_PLAYBACK_CONTINUOUS));
    assert(!xiaotai_media_start(g));

    uint8_t data[PACKET];
    const xiaotai_media_frame_t frame = {.data = data, .size = sizeof data, .format = XIAOTAI_FRAME_PCMA};
    memset(data, 0xaa, sizeof data);
    memset(data, 0x2a, sizeof data / 2); /* Full-scale step exercises clipping. */
    size_t n;
    for (unsigned i = 0; i < PRIME_PACKETS; ++i) {
        assert(xiaotai_media_submit(g, &frame) == XIAOTAI_FRAME_OK);
        assert(!xiaotai_media_bridge_downlink(&reference, data, PACKET, expected + i * FRAME, FRAME, &n));
        assert(n == FRAME);
    }
    assert(reference.up.clipped);
    assert(xiaotai_signal_take(&entered, 3000));
    const size_t offset = LOUD + gaps * FRAME;
    memset(expected + LOUD, 0, gaps * FRAME * sizeof *expected);
    const uint32_t previous = gaps ? reference.up.clipped : 0;
    if (gaps) xiaotai_media_up2_reset(&reference.up, 0);
    memset(data, 0xd5, sizeof data); /* Near silence, distinct from digital zero. */
    assert(!xiaotai_media_bridge_downlink(&reference, data, PACKET, expected + offset, FRAME, &n));
    assert(n == FRAME);
    expected_count = offset + FRAME;
    assert(xiaotai_media_submit(g, &frame) == XIAOTAI_FRAME_OK);
    xiaotai_signal_give(&resume);
    const int64_t deadline = xiaotai_time_us() + 150000; /* Below the 320 ms prime timeout. */
    while (atomic_load(&played_count) < expected_count) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    xiaotai_media_diagnostics_t diag;
    assert(!xiaotai_media_get_diagnostics(g, &diag));
    assert(diag.decoded_samples == LOUD + FRAME && !diag.audio_drops);
    assert(diag.playback_write_errors == (unsigned)fail_first);
    assert(xiaotai_media_stop(g, 1000) == (fail_first ? XIAOTAI_MEDIA_IO : XIAOTAI_MEDIA_OK));
    assert(!memcmp(played, expected, offset * sizeof *played));
    for (size_t i = 0; i < FRAME; ++i) assert(played[offset + i] == expected[offset + i]);
    assert(xiaotai_media_bridge_close(&reference));
    assert(played_clipped == previous + reference.stats.clipped);
    pause_at = 0;
    fail_padding = false;
}

int main(void)
{
    assert(xiaotai_hal_init() == XIAOTAI_OK);
    assert(!xiaotai_signal_init(&entered) && !xiaotai_signal_init(&resume));
    uint64_t generation = 0;
    assert(xiaotai_media_flush_playback(0) == XIAOTAI_MEDIA_INVALID);
    const xiaotai_media_config_t silent = {.decode_audio = true};
    assert(!xiaotai_media_prepare(++generation, &silent));
    assert(!xiaotai_media_start(generation));
    assert(xiaotai_media_flush_playback(generation) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_stop(generation, 1000));
    interrupt_playback(++generation, XIAOTAI_PLAYBACK_DEFAULT);
    interrupt_playback(++generation, XIAOTAI_PLAYBACK_BURST);
    interrupt_playback(++generation, XIAOTAI_PLAYBACK_CONTINUOUS);
    recover(++generation, 0, false);
    recover(++generation, 0, true);
    recover(++generation, 1, false);
    recover(++generation, 3, false);

    /* Boards with external RAM keep 20 s, 320000 bytes. */
    burst(++generation, true, BURST_EXTERNAL, PACKET);

    /* Without external RAM a session starts and holds 400 ms, whatever the block size. */
    burst(++generation, false, BURST_INTERNAL, PACKET);
    burst(++generation, false, BURST_INTERNAL, XIAOTAI_PCMA_DOWN_MAX);
    /* 300 does not divide the queue: 200 bytes stay free after ten blocks. */
    burst(++generation, false, BURST_INTERNAL, 300);

    /* The other policies are the same size on every board. */
    for (int external = 0; external < 2; external++) {
        atomic_store(&external_ram, external != 0);
        assert(queue_bytes(++generation, XIAOTAI_PLAYBACK_DEFAULT) == 8U * XIAOTAI_PCMA_DOWN_MAX * sizeof(uint16_t));
        assert(xiaotai_media_stop(generation, 0) == XIAOTAI_MEDIA_OK);
        assert(queue_bytes(++generation, XIAOTAI_PLAYBACK_CONTINUOUS) ==
               (XIAOTAI_PCMA_RATE_HZ * 320U / 1000U + XIAOTAI_PCMA_DOWN_MAX) * sizeof(uint16_t));
        assert(xiaotai_media_stop(generation, 0) == XIAOTAI_MEDIA_OK);
    }

    xiaotai_signal_deinit(&entered);
    xiaotai_signal_deinit(&resume);
    printf("core_media_playback_queue: PASS\n");
    return 0;
}
