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
static bool sim_dma_ring;
static _Atomic int64_t dma_tail_us;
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
    if (sim_dma_ring) {
        enum { DMA_RING_US = 90000 }; /* 6 x 240 frames @ 16 kHz = 90 ms CoreS3-Lite I2S TX DMA ring */
        const int64_t block_us = (int64_t)n * 1000000LL / XIAOTAI_MEDIA_BOARD_RATE;
        int64_t now = xiaotai_time_us();
        int64_t tail = atomic_load(&dma_tail_us);
        if (tail < now) tail = now;
        while (tail + block_us - now > DMA_RING_US) {
            xiaotai_delay_ms(1);
            now = xiaotai_time_us();
        }
        atomic_store(&dma_tail_us, tail + block_us);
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

static void apply_burst_fade(int16_t *samples, size_t count)
{
    enum { FADE_SAMPLES = XIAOTAI_MEDIA_BOARD_RATE * 5 / 1000 };
    const size_t limit = count < FADE_SAMPLES ? count : FADE_SAMPLES;
    for (size_t i = 0; i < limit; ++i)
        samples[i] = (int16_t)(((int32_t)samples[i] * (int32_t)i) / (int32_t)FADE_SAMPLES);
}

static xiaotai_frame_result_t submit_filled(uint64_t generation, uint8_t value, size_t size)
{
    uint8_t data[XIAOTAI_PCMA_DOWN_MAX];
    assert(size <= sizeof data);
    memset(data, value, size);
    const xiaotai_media_frame_t frame = {.data = data, .size = size, .format = XIAOTAI_FRAME_PCMA};
    const xiaotai_frame_result_t result = xiaotai_media_submit(generation, &frame);
    if (result == XIAOTAI_FRAME_OK) {
        size_t n = 0;
        assert(expected_count + 2U * size <= PLAYED_MAX);
        const xiaotai_err_t err =
            xiaotai_media_bridge_downlink(&reference, data, size, expected + expected_count, 2U * size, &n);
        assert(err == XIAOTAI_OK);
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

    /* A drained queue takes blocks again continuously while DMA tail is active. */
    assert(submit(generation, index++, block) == XIAOTAI_FRAME_OK);
    apply_burst_fade(expected, expected_count);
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
    if (policy == XIAOTAI_PLAYBACK_BURST) apply_burst_fade(expected, 160);
    assert(xiaotai_media_bridge_close(&reference));
    assert(!xiaotai_media_bridge_open(&reference));
    pthread_t producer;
    assert(!pthread_create(&producer, NULL, refill, &g));
    assert(!xiaotai_media_flush_playback(g));
    assert(!pthread_join(producer, NULL));
    if (policy == XIAOTAI_PLAYBACK_CONTINUOUS) {
        xiaotai_delay_ms(30); /* Re-prime instead of playing or padding. */
        assert(atomic_load(&played_count) == 160);
    } else if (policy == XIAOTAI_PLAYBACK_BURST) {
        xiaotai_delay_ms(20); /* Post-flush burst re-primes before playing. */
        assert(atomic_load(&played_count) == 160);
        apply_burst_fade(expected + 160, expected_count - 160);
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

/* CS3-RC4-P1-01: BURST waits up to 60 ms / 480 B before starting, ramps in
 * linearly over 5 ms (80 samples @ 16 kHz), absorbs mild first-packet jitter
 * without underrunning, and stays bit-exact after the 5 ms ramp. */
static void burst_prime_fade_and_jitter(uint64_t g)
{
    enum { FADE_SAMPLES = XIAOTAI_MEDIA_BOARD_RATE * 5 / 1000 };
    const uint8_t tone = xiaotai_media_alaw_encode_sample(16000);
    atomic_store(&external_ram, true);
    atomic_store(&played_count, 0);
    expected_count = 0;
    xiaotai_media_bridge_init(&reference);
    xiaotai_err_t err = xiaotai_media_bridge_open(&reference);
    assert(err == XIAOTAI_OK);
    unpaced = false;
    assert(queue_bytes(g, XIAOTAI_PLAYBACK_BURST) == BURST_EXTERNAL * sizeof(uint16_t));
    xiaotai_media_status_t st = xiaotai_media_start(g);
    assert(st == XIAOTAI_MEDIA_OK);

    /* One 20 ms packet (160 B < 480 B) must wait in the prime buffer. */
    xiaotai_frame_result_t fr = submit_filled(g, tone, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(20);
    assert(atomic_load(&played_count) == 0);

    /* Two 20 ms packets (320 B < 480 B) still stay buffered before 60 ms. */
    fr = submit_filled(g, tone, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(10);
    assert(atomic_load(&played_count) == 0);

    /* Reaching 480 B (60 ms) releases playback smoothly with a 5 ms ramp. */
    fr = submit_filled(g, tone, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    wait_played();
    st = xiaotai_media_stop(g, 1000);
    assert(st == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&played_count) == expected_count);
    assert(expected_count == 3U * 2U * PACKET);

    /* Verify smooth monotonic linear ramp on [0..79] and bit-exact on [80..end]. */
    assert(expected[0] > 10000);
    assert(played[0] == 0);
    const int32_t max_step = ((int32_t)expected[FADE_SAMPLES - 1] / (int32_t)FADE_SAMPLES) + 2;
    for (size_t i = 0; i < FADE_SAMPLES; ++i) {
        const int16_t want = (int16_t)(((int32_t)expected[i] * (int32_t)i) / (int32_t)FADE_SAMPLES);
        assert(played[i] == want);
        if (i > 0) {
            assert(played[i] >= played[i - 1]);
            assert((int32_t)played[i] - (int32_t)played[i - 1] <= max_step);
        }
    }
    assert(!memcmp(played + FADE_SAMPLES, expected + FADE_SAMPLES, (expected_count - FADE_SAMPLES) * sizeof *played));
    bool closed = xiaotai_media_bridge_close(&reference);
    assert(closed);

    /* With unpaced 10 ms writes, 60 ms prime absorbs a 25 ms arrival jitter
     * on packet 4 without underrunning or re-triggering fade-in. */
    const uint64_t g2 = g + 1;
    atomic_store(&played_count, 0);
    expected_count = 0;
    xiaotai_media_bridge_init(&reference);
    err = xiaotai_media_bridge_open(&reference);
    assert(err == XIAOTAI_OK);
    unpaced = true;
    assert(queue_bytes(g2, XIAOTAI_PLAYBACK_BURST) == BURST_EXTERNAL * sizeof(uint16_t));
    st = xiaotai_media_start(g2);
    assert(st == XIAOTAI_MEDIA_OK);
    for (unsigned i = 0; i < 3; ++i) {
        fr = submit_filled(g2, tone, PACKET);
        assert(fr == XIAOTAI_FRAME_OK);
    }
    xiaotai_delay_ms(25);
    fr = submit_filled(g2, tone, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    apply_burst_fade(expected, expected_count);
    wait_played();
    st = xiaotai_media_stop(g2, 1000);
    unpaced = false;
    assert(st == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&played_count) == expected_count);
    assert(!memcmp(played, expected, expected_count * sizeof *played));
    closed = xiaotai_media_bridge_close(&reference);
    assert(closed);
}

/* Short utterances (< 480 B, including sub-5 ms fragments < 40 B) must release
 * after the 60 ms prime deadline without stalling or dropping tail samples. */
static void burst_short_utterance_deadline(uint64_t g)
{
    const size_t sizes[] = {PACKET, 20}; /* 20 ms (320 samples) and 2.5 ms (40 samples < 80 fade) */
    const uint8_t tone = xiaotai_media_alaw_encode_sample(14000);
    atomic_store(&external_ram, false);
    unpaced = false;
    for (size_t k = 0; k < sizeof sizes / sizeof sizes[0]; ++k) {
        const uint64_t gen = g + k;
        atomic_store(&played_count, 0);
        expected_count = 0;
        xiaotai_media_bridge_init(&reference);
        const xiaotai_err_t err = xiaotai_media_bridge_open(&reference);
        assert(err == XIAOTAI_OK);
        assert(queue_bytes(gen, XIAOTAI_PLAYBACK_BURST) == BURST_INTERNAL * sizeof(uint16_t));
        xiaotai_media_status_t st = xiaotai_media_start(gen);
        assert(st == XIAOTAI_MEDIA_OK);

        const int64_t t0 = xiaotai_time_us();
        const xiaotai_frame_result_t fr = submit_filled(gen, tone, sizes[k]);
        assert(fr == XIAOTAI_FRAME_OK);
        apply_burst_fade(expected, expected_count);
        xiaotai_delay_ms(25);
        assert(atomic_load(&played_count) == 0);
        wait_played();
        const int64_t elapsed_us = xiaotai_time_us() - t0;
        assert(elapsed_us >= 45000 && elapsed_us < 500000);

        st = xiaotai_media_stop(gen, 1000);
        assert(st == XIAOTAI_MEDIA_OK);
        assert(atomic_load(&played_count) == expected_count);
        assert(played[0] == 0);
        assert(!memcmp(played, expected, expected_count * sizeof *played));
        const bool closed = xiaotai_media_bridge_close(&reference);
        assert(closed);
    }
}

/* After a loud BURST utterance drains to idle, up2.history must be zeroed so a
 * subsequent near-silent utterance carries no residual FIR ringing or pop. */
static void burst_idle_resets_up2_history(uint64_t g)
{
    const uint8_t loud = xiaotai_media_alaw_encode_sample(30000);
    const uint8_t quiet = xiaotai_media_alaw_encode_sample(0); /* 0xd5 */
    atomic_store(&external_ram, true);
    atomic_store(&played_count, 0);
    expected_count = 0;
    xiaotai_media_bridge_init(&reference);
    const xiaotai_err_t err = xiaotai_media_bridge_open(&reference);
    assert(err == XIAOTAI_OK);
    unpaced = false;
    assert(queue_bytes(g, XIAOTAI_PLAYBACK_BURST) == BURST_EXTERNAL * sizeof(uint16_t));
    xiaotai_media_status_t st = xiaotai_media_start(g);
    assert(st == XIAOTAI_MEDIA_OK);

    /* Utterance 1: 60 ms loud burst saturating up2.history with +30000. */
    for (unsigned i = 0; i < 3; ++i) {
        const xiaotai_frame_result_t fr = submit_filled(g, loud, PACKET);
        assert(fr == XIAOTAI_FRAME_OK);
    }
    const size_t first_end = expected_count;
    apply_burst_fade(expected, first_end);
    wait_played();
    /* Wait past 60 ms DMA tail + 20 ms idle grace so worker enters idle reset. */
    xiaotai_delay_ms(105);

    /* Utterance 2: near-silence must re-prime and see zeroed up2.history. */
    memset(reference.up.history, 0, sizeof reference.up.history);
    xiaotai_frame_result_t fr = submit_filled(g, quiet, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(20);
    assert(atomic_load(&played_count) == first_end);
    for (unsigned i = 0; i < 2; ++i) {
        fr = submit_filled(g, quiet, PACKET);
        assert(fr == XIAOTAI_FRAME_OK);
    }
    apply_burst_fade(expected + first_end, expected_count - first_end);
    wait_played();

    st = xiaotai_media_stop(g, 1000);
    assert(st == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&played_count) == expected_count);
    for (size_t i = first_end; i < first_end + 64; ++i) {
        assert(played[i] >= -32 && played[i] <= 32);
    }
    assert(!memcmp(played, expected, expected_count * sizeof *played));
    const bool closed = xiaotai_media_bridge_close(&reference);
    assert(closed);
}

/* Wait up to max_ms for played_count to reach target (used to prove no mid-stream re-prime). */
static void wait_played_bounded(size_t target, uint32_t max_ms)
{
    const int64_t deadline = xiaotai_time_us() + (int64_t)max_ms * 1000LL;
    while (atomic_load(&played_count) < target) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
}

/* PR #1251 R1 [P1-2]: Real ESP32-S3 boards use XIAOTAI_AUDIO_OUTPUT_PACED with a
 * 90 ms non-blocking I2S TX DMA ring. When the first 3 packets (60 ms) drain into
 * the DMA ring in < 1 ms, s->count drops to 0 while the audio is still playing in
 * hardware. Mid-utterance packets 4..7 must NOT trigger a second prime, up2.history
 * reset, or 5 ms fade-in dip; idle reset may occur only after DMA tail + grace, and
 * flush_pending must immediately clear burst_tail_us and re-arm priming/fade-in. */
static void burst_paced_dma_ring(uint64_t g)
{
    const uint8_t loud = xiaotai_media_alaw_encode_sample(24000);
    const uint8_t quiet = xiaotai_media_alaw_encode_sample(0); /* 0xd5 */
    atomic_store(&external_ram, true);
    atomic_store(&played_count, 0);
    expected_count = 0;
    xiaotai_media_bridge_init(&reference);
    xiaotai_err_t err = xiaotai_media_bridge_open(&reference);
    assert(err == XIAOTAI_OK);
    unpaced = false; /* XIAOTAI_AUDIO_OUTPUT_PACED */
    sim_dma_ring = true;
    atomic_store(&dma_tail_us, 0);
    assert(queue_bytes(g, XIAOTAI_PLAYBACK_BURST) == BURST_EXTERNAL * sizeof(uint16_t));
    xiaotai_media_status_t st = xiaotai_media_start(g);
    assert(st == XIAOTAI_MEDIA_OK);

    /* Utterance 1: 7 real-time packets (20 ms nominal + realistic jitter). */
    xiaotai_frame_result_t fr = submit_filled(g, loud, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(20);
    assert(atomic_load(&played_count) == 0);

    fr = submit_filled(g, loud, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(20);
    assert(atomic_load(&played_count) == 0);

    /* Packet 3 hits 480 B: all 3 packets (60 ms) drain non-blocking into 90 ms DMA ring. */
    fr = submit_filled(g, loud, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    wait_played_bounded(3U * 2U * PACKET, 30);

    /* Packets 4..7 arrive at 20 ms +/- 5 ms jitter: must play immediately without re-priming. */
    const uint32_t gaps_ms[] = {20, 25, 15, 25};
    for (size_t k = 0; k < sizeof gaps_ms / sizeof gaps_ms[0]; ++k) {
        xiaotai_delay_ms(gaps_ms[k]);
        fr = submit_filled(g, loud, PACKET);
        assert(fr == XIAOTAI_FRAME_OK);
        wait_played_bounded(expected_count, 25);
    }
    const size_t utt1_end = expected_count;
    assert(utt1_end == 7U * 2U * PACKET);
    apply_burst_fade(expected, utt1_end);
    assert(played[0] == 0);
    assert(!memcmp(played, expected, utt1_end * sizeof *played));

    /* Wait past DMA tail + 20 ms idle grace so worker performs genuine idle reset. */
    const int64_t idle_target = atomic_load(&dma_tail_us) + 45000LL;
    while (xiaotai_time_us() < idle_target) xiaotai_delay_ms(2);

    /* Utterance 2: near-silence must re-prime and start with zeroed up2.history. */
    memset(reference.up.history, 0, sizeof reference.up.history);
    fr = submit_filled(g, quiet, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(20);
    assert(atomic_load(&played_count) == utt1_end);
    for (unsigned i = 0; i < 2; ++i) {
        fr = submit_filled(g, quiet, PACKET);
        assert(fr == XIAOTAI_FRAME_OK);
    }
    const size_t utt2_end = expected_count;
    apply_burst_fade(expected + utt1_end, utt2_end - utt1_end);
    wait_played_bounded(utt2_end, 40);
    for (size_t i = utt1_end; i < utt1_end + 64; ++i) {
        assert(played[i] >= -32 && played[i] <= 32);
    }
    assert(!memcmp(played, expected, utt2_end * sizeof *played));

    /* Utterance 3: flush_playback immediately clears burst_tail_us even while
     * Utterance 2's 60 ms audio is still live inside the DMA tail window. */
    st = xiaotai_media_flush_playback(g);
    assert(st == XIAOTAI_MEDIA_OK);
    atomic_store(&dma_tail_us, 0);
    bool closed = xiaotai_media_bridge_close(&reference);
    assert(closed);
    err = xiaotai_media_bridge_open(&reference);
    assert(err == XIAOTAI_OK);

    fr = submit_filled(g, loud, PACKET);
    assert(fr == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(20);
    assert(atomic_load(&played_count) == utt2_end);
    for (unsigned i = 0; i < 2; ++i) {
        fr = submit_filled(g, loud, PACKET);
        assert(fr == XIAOTAI_FRAME_OK);
    }
    apply_burst_fade(expected + utt2_end, expected_count - utt2_end);
    wait_played_bounded(expected_count, 40);
    assert(played[utt2_end] == 0);
    assert(!memcmp(played, expected, expected_count * sizeof *played));

    st = xiaotai_media_stop(g, 1000);
    sim_dma_ring = false;
    atomic_store(&dma_tail_us, 0);
    assert(st == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&played_count) == expected_count);
    closed = xiaotai_media_bridge_close(&reference);
    assert(closed);
}

/* PR #1251 R1 [P2-2]: Two consecutive 20 B packets (40 + 40 samples @ 16 kHz)
 * must advance fade_pos smoothly across the packet boundary from 0..39 to 40..79,
 * with a third 20 B packet playing unscaled bit-exact from sample 80 onward. */
static void burst_cross_packet_fade(uint64_t g)
{
    enum { FADE_SAMPLES = XIAOTAI_MEDIA_BOARD_RATE * 5 / 1000, SMALL_PKT = 20 };
    const uint8_t tone = xiaotai_media_alaw_encode_sample(14000);
    atomic_store(&external_ram, false);
    atomic_store(&played_count, 0);
    expected_count = 0;
    xiaotai_media_bridge_init(&reference);
    const xiaotai_err_t err = xiaotai_media_bridge_open(&reference);
    assert(err == XIAOTAI_OK);
    unpaced = false;
    assert(queue_bytes(g, XIAOTAI_PLAYBACK_BURST) == BURST_INTERNAL * sizeof(uint16_t));
    xiaotai_media_status_t st = xiaotai_media_start(g);
    assert(st == XIAOTAI_MEDIA_OK);

    for (unsigned i = 0; i < 3; ++i) {
        const xiaotai_frame_result_t fr = submit_filled(g, tone, SMALL_PKT);
        assert(fr == XIAOTAI_FRAME_OK);
    }
    wait_played();
    st = xiaotai_media_stop(g, 1000);
    assert(st == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&played_count) == expected_count);
    assert(expected_count == 3U * 2U * SMALL_PKT);
    assert(played[0] == 0);
    assert(played[40] > played[39] || played[40] == played[39]);
    assert(played[40] > 0);
    for (size_t i = 0; i < FADE_SAMPLES; ++i) {
        const int16_t want = (int16_t)(((int32_t)expected[i] * (int32_t)i) / (int32_t)FADE_SAMPLES);
        assert(played[i] == want);
        if (i > 0) assert(played[i] >= played[i - 1]);
    }
    assert(!memcmp(played + FADE_SAMPLES, expected + FADE_SAMPLES,
                   (expected_count - FADE_SAMPLES) * sizeof *played));
    const bool closed = xiaotai_media_bridge_close(&reference);
    assert(closed);
}

/* Defect 4: In XIAOTAI_PLAYBACK_BURST mode, when a local prompt mix keeps the
 * output worker writing silence+prompt blocks after an utterance drains, the
 * !packet.size branch must also reset primed and s->prime_deadline so the next
 * utterance still completes its 60 ms / 480 B prebuffer without skipping ahead
 * or stalling a short utterance's 60 ms deadline. */
static void burst_mix_silence_resets_prime(uint64_t g)
{
    static const uint8_t mix_wav[48] = {'R', 'I', 'F', 'F', 40,  0,   0,   0,   'W', 'A', 'V', 'E',
                                        'f', 'm', 't', ' ', 16,  0,   0,   0,   1,   0,   1,   0,
                                        0x80, 0x3e, 0, 0,   0,   0x7d, 0,  0,   2,   0,   16,  0,
                                        'd', 'a', 't', 'a', 4,   0,   0,   0,   0,   4,   0,   4};
    const uint8_t tone = xiaotai_media_alaw_encode_sample(16000);
    atomic_store(&external_ram, true);
    atomic_store(&played_count, 0);
    expected_count = 0;
    xiaotai_media_bridge_init(&reference);
    assert(xiaotai_media_bridge_open(&reference) == XIAOTAI_OK);
    unpaced = true;
    assert(xiaotai_media_load_prompt(9, mix_wav, sizeof mix_wav) == XIAOTAI_MEDIA_OK);
    assert(queue_bytes(g, XIAOTAI_PLAYBACK_BURST) == BURST_EXTERNAL * sizeof(uint16_t));
    assert(xiaotai_media_start(g) == XIAOTAI_MEDIA_OK);

    /* Utterance 1: 3 x 20 ms packets (480 B -> 960 decoded samples). */
    for (unsigned i = 0; i < 3U; ++i) {
        assert(submit_filled(g, tone, PACKET) == XIAOTAI_FRAME_OK);
    }
    xiaotai_media_diagnostics_t diag = {0};
    int64_t deadline = xiaotai_time_us() + 3000000LL;
    do {
        assert(xiaotai_time_us() < deadline);
        assert(xiaotai_media_get_diagnostics(g, &diag) == XIAOTAI_MEDIA_OK);
        if (diag.decoded_samples < 960U) xiaotai_delay_ms(2);
    } while (diag.decoded_samples < 960U);
    assert(diag.decoded_samples == 960U);

    /* Start mixing while Utterance 1 drains; wait until >= 2 silence+prompt blocks are written. */
    assert(xiaotai_media_mix_start(g, 1, 9, 0) == XIAOTAI_MEDIA_OK);
    const size_t mix_mark_1 = atomic_load(&played_count) + 640U;
    deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(&played_count) < mix_mark_1) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(2);
    }

    /* Utterance 2: first 20 ms packet (160 B < 480 B) must NOT skip 60 ms prebuffering. */
    assert(submit_filled(g, tone, PACKET) == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(25);
    assert(xiaotai_media_get_diagnostics(g, &diag) == XIAOTAI_MEDIA_OK);
    assert(diag.decoded_samples == 960U);

    /* Submitting packets 2 and 3 reaches 480 B and releases Utterance 2 immediately. */
    assert(submit_filled(g, tone, PACKET) == XIAOTAI_FRAME_OK);
    assert(submit_filled(g, tone, PACKET) == XIAOTAI_FRAME_OK);
    deadline = xiaotai_time_us() + 3000000LL;
    do {
        assert(xiaotai_time_us() < deadline);
        assert(xiaotai_media_get_diagnostics(g, &diag) == XIAOTAI_MEDIA_OK);
        if (diag.decoded_samples < 1920U) xiaotai_delay_ms(2);
    } while (diag.decoded_samples < 1920U);
    assert(diag.decoded_samples == 1920U);

    /* Utterance 3: short 1-packet utterance during active mix must prebuffer initially
     * and then release after the 60 ms deadline without being repeatedly postponed. */
    const size_t mix_mark_2 = atomic_load(&played_count) + 640U;
    deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(&played_count) < mix_mark_2) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(2);
    }
    assert(submit_filled(g, tone, PACKET) == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(25);
    assert(xiaotai_media_get_diagnostics(g, &diag) == XIAOTAI_MEDIA_OK);
    assert(diag.decoded_samples == 1920U);
    deadline = xiaotai_time_us() + 500000LL;
    do {
        assert(xiaotai_time_us() < deadline);
        assert(xiaotai_media_get_diagnostics(g, &diag) == XIAOTAI_MEDIA_OK);
        if (diag.decoded_samples < 2240U) xiaotai_delay_ms(2);
    } while (diag.decoded_samples < 2240U);
    assert(diag.decoded_samples == 2240U);

    /* Utterance 4: cancel mix after silence-mix pad, then verify next utterance still primes. */
    const size_t mix_mark_3 = atomic_load(&played_count) + 640U;
    deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(&played_count) < mix_mark_3) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(2);
    }
    assert(xiaotai_media_mix_cancel(g, 1) == XIAOTAI_MEDIA_OK);
    assert(submit_filled(g, tone, PACKET) == XIAOTAI_FRAME_OK);
    xiaotai_delay_ms(25);
    assert(xiaotai_media_get_diagnostics(g, &diag) == XIAOTAI_MEDIA_OK);
    assert(diag.decoded_samples == 2240U);
    assert(submit_filled(g, tone, PACKET) == XIAOTAI_FRAME_OK);
    assert(submit_filled(g, tone, PACKET) == XIAOTAI_FRAME_OK);
    deadline = xiaotai_time_us() + 3000000LL;
    do {
        assert(xiaotai_time_us() < deadline);
        assert(xiaotai_media_get_diagnostics(g, &diag) == XIAOTAI_MEDIA_OK);
        if (diag.decoded_samples < 3200U) xiaotai_delay_ms(2);
    } while (diag.decoded_samples < 3200U);
    assert(diag.decoded_samples == 3200U);

    assert(xiaotai_media_stop(g, 1000) == XIAOTAI_MEDIA_OK);
    unpaced = false;
    assert(xiaotai_media_load_prompt(0, NULL, 0) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_bridge_close(&reference));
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
    burst_paced_dma_ring(++generation);
    burst_cross_packet_fade(++generation);
    burst_prime_fade_and_jitter(++generation);
    ++generation; /* burst_prime_fade_and_jitter uses g and g + 1 */
    burst_short_utterance_deadline(++generation);
    ++generation; /* burst_short_utterance_deadline uses g and g + 1 */
    burst_idle_resets_up2_history(++generation);
    burst_mix_silence_resets_prime(++generation);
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
