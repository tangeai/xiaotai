// SPDX-License-Identifier: MIT
#include "../stream/device_playout.h"
#include "xiaotai/framework.h"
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
static bool fail_concealment;
static atomic_uint written, allocations, levels;

xiaotai_err_t __wrap_xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)args;
    (void)data;
    (void)size;
    if (!strcmp(name, "media.output_level")) ++levels;
    return XIAOTAI_OK;
}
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
    return fail_concealment && n == 1 ? XIAOTAI_FAIL : XIAOTAI_OK;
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

#ifdef XT_TRANSPORT_REPLAY
void replay_start(void);
void replay_packet(unsigned generation, uint8_t *data, unsigned bytes, uint32_t timestamp);
void replay_stop(void);

static JitterSnapshot last;
JitterSnapshot __real_xt_jitter_snapshot(const Jitter *q);
JitterSnapshot __wrap_xt_jitter_snapshot(const Jitter *q)
{
    last = __real_xt_jitter_snapshot(q);
    return last;
}
#endif

static void submit(unsigned i, unsigned bytes, unsigned offset)
{
    uint8_t data[640];
    for (unsigned j = 0; j < bytes; ++j) data[j] = (i + j / 160) % 2 ? 0x2a : 0xaa;
#ifdef XT_TRANSPORT_REPLAY
    replay_packet(generation, data, bytes, i * 20u + offset - 120u);
#else
    xiaotai_media_frame_t f = {.format = XIAOTAI_FRAME_PCMA, .data = data, .size = bytes,
                               .timestamp_ms = i * 20u + offset - 120u};
    assert(!xiaotai_media_submit(generation, &f));
#endif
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
#ifdef XT_TRANSPORT_REPLAY
    /* Five packets for five slots, then fifteen single-slot packets.
     * Drop 1/2/4 of 20 originals. The late duplicate is extra. */
    for (unsigned ms = 0; ms < 20; ms += 5) submit(4, 40, ms);
    submit(0, 640, 0);
#else
    submit(2, 320, 0);
    submit(0, 320, 0);
    submit(4, 80, 0);
    submit(4, 80, 10);
#endif
    for (unsigned i = 5; i < 20; ++i) {
        await_frames(i - 4);
#ifdef XT_TRANSPORT_REPLAY
        if (i == 7) submit(0, 160, 0); /* late copy, already played */
#endif
        if (i < 8 || i >= 8 + losses) submit(i, 160, 0);
    }
    await_frames(20);
    for (unsigned i = 0; i < 20; ++i) {
        int sample = output[i][200];
        if (i >= 8 && i < 8 + losses) assert(sample < 0 && sample > output[i - 1][200]);
        else assert(i % 2 ? sample < -20000 : sample > 20000);
    }
#ifdef XT_TRANSPORT_REPLAY
    assert(!xiaotai_media_stop(generation, 1000));
    assert(last.target_depth >= 2 && last.target_depth <= 8 && !last.current_depth);
    assert(last.reordered == 4 && last.late_drop == 1 && last.plc_needed == losses);
    assert(last.popped == 20 - losses && allocations == before);
#else
    assert(!xiaotai_media_flush_playback(generation));
    written = 0;
    submit(0, 160, 0);
    await_frames(1);
    assert(output[0][200] > 20000 && allocations == before);
    /* A new sender clock must not leave hours of silence in the queue. */
    submit(1, 160, 3600000);
    assert(!xiaotai_media_stop(generation, 1000));
    assert(output[written - 1][200] < -20000);
#endif
}

static void short_clocks(void)
{
    DevicePlayout p = {0};
    uint8_t data[160] = {0};
    JitterFrame f = {.data = data, .size = 80};
    playout_reset(&p);
    playout_feed(&p, f, 0);
    f.media_ms = 3600000;
    f.size = 160;
    playout_feed(&p, f, 10);
    assert(p.jitter.count == 1 && p.jitter.slots[0].media_ms == f.media_ms);

    playout_reset(&p);
    f.media_ms = 0;
    playout_feed(&p, f, 0);
    f.size = 80;
    f.media_ms = 1000;
    playout_feed(&p, f, 1);
    f.media_ms += 10;
    playout_feed(&p, f, 2);
    assert(!p.filled && p.jitter.count == 2 && p.jitter.slots[1].media_ms == 1000);
}

static void continuous_metrics(void)
{
    const xiaotai_media_config_t cfg = {.decode_audio = true, .playback = true};
    ++generation;
    written = levels = 0;
    fail_concealment = true;
    assert(!xiaotai_media_prepare_profile(generation, &cfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
    assert(!xiaotai_media_start(generation));
    submit(0, 160, 0);
    await_frames(1);
    xiaotai_media_diagnostics_t first, end;
    assert(!xiaotai_media_get_diagnostics(generation, &first));
    await_frames(9);
    assert(!xiaotai_media_get_diagnostics(generation, &end));
    assert(end.decoded_samples == 320 && first.decoded_rms == end.decoded_rms);
    assert(end.playback_write_errors == 1 && !end.audio_drops && levels == 1);
    assert(output[1][200] && !output[8][200]);
    assert(xiaotai_media_stop(generation, 1000) == XIAOTAI_MEDIA_IO);
    fail_concealment = false;
}

int main(void)
{
    assert(!xiaotai_hal_init());
#ifdef XT_TRANSPORT_REPLAY
    replay_start();
#endif
    short_clocks();
    continuous_metrics();
    replay(0, XIAOTAI_PLAYBACK_DEFAULT);
    replay(1, XIAOTAI_PLAYBACK_DEFAULT);
    replay(2, XIAOTAI_PLAYBACK_CONTINUOUS);
    replay(4, XIAOTAI_PLAYBACK_BURST);
#ifdef XT_TRANSPORT_REPLAY
    replay_stop();
#endif
    return 0;
}
