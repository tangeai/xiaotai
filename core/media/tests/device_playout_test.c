// SPDX-License-Identifier: MIT
#include "xiaotai/board_ops.h"
#include "xiaotai/media.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <stdatomic.h>
#include <string.h>

static unsigned generation;
static atomic_uint written, allocations;
static int16_t output[64][320];

void *__real_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size);
void *__wrap_xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    ++allocations;
    return __real_xiaotai_mem_alloc(kind, size);
}

static xiaotai_err_t ok(void *p) { (void)p; return XIAOTAI_OK; }
static xiaotai_err_t volume(void *p, uint8_t v) { (void)p; (void)v; return XIAOTAI_OK; }
static xiaotai_err_t play(void *p, void *data, size_t bytes)
{
    (void)p;
    unsigned n = written;
    assert(n < 64 && bytes == sizeof output[n]);
    memcpy(output[n], data, bytes);
    ++written;
    return XIAOTAI_OK;
}

static const xiaotai_audio_output_t *speaker(void *p, size_t index)
{
    (void)p;
    static const xiaotai_audio_output_t out = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.flags = XIAOTAI_AUDIO_OUTPUT_PACED, .max_write_frames = 320},
        .open = ok, .close = ok, .write = play, .set_volume = volume};
    return index ? NULL : &out;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_output = speaker};
    return &board;
}

static void submit(unsigned i, unsigned bytes, unsigned offset)
{
    uint8_t data[320];
    for (unsigned j = 0; j < bytes; ++j) data[j] = (i + j / 160) % 2 ? 0x2a : 0xaa;
    xiaotai_media_frame_t f = {.format = XIAOTAI_FRAME_PCMA, .data = data, .size = bytes,
                               .timestamp_ms = i * 20u + offset - 120u};
    assert(!xiaotai_media_submit(generation, &f));
    memset(data, 0, sizeof data);
}

static void await_frames(unsigned n)
{
    for (unsigned i = 0; written < n && i < 2000; ++i) xiaotai_delay_ms(1);
    assert(written >= n);
}

static void replay(unsigned losses, xiaotai_playback_policy_t policy)
{
    const xiaotai_media_config_t cfg = {.decode_audio = true, .playback = true};
    ++generation;
    written = 0;
    assert(!xiaotai_media_prepare_profile(generation, &cfg, policy, XIAOTAI_H264_LIVE));
    assert(!xiaotai_media_start(generation));
    unsigned before = allocations;
    submit(2, 320, 0);
    submit(0, 320, 0);
    submit(4, 80, 0);
    submit(4, 80, 10);
    for (unsigned i = 5; i < 20; ++i) {
        await_frames(i - 4);
        if (i < 8 || i >= 8 + losses) submit(i, 160, 0);
    }
    await_frames(20);
    for (unsigned i = 0; i < 20; ++i) {
        int sample = output[i][200];
        if (i >= 8 && i < 8 + losses) assert(sample < 0 && sample > output[i - 1][200]);
        else assert(i % 2 ? sample < -20000 : sample > 20000);
    }
    assert(!xiaotai_media_flush_playback(generation));
    written = 0;
    submit(0, 160, 0);
    await_frames(1);
    assert(output[0][200] > 20000 && allocations == before);
    /* A new sender clock must not leave hours of silence in the queue. */
    submit(1, 160, 3600000);
    assert(!xiaotai_media_stop(generation, 1000));
    assert(output[written - 1][200] < -20000);
}

int main(void)
{
    assert(!xiaotai_hal_init());
    replay(0, XIAOTAI_PLAYBACK_DEFAULT);
    replay(1, XIAOTAI_PLAYBACK_DEFAULT);
    replay(2, XIAOTAI_PLAYBACK_CONTINUOUS);
    replay(4, XIAOTAI_PLAYBACK_BURST);
    return 0;
}
