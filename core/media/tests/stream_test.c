// SPDX-License-Identifier: MIT
/* Real codec and worker pipeline with simulated physical devices. */
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "xiaotai/framework.h"
#include "../sense/local.h"
#include "../stream/canvas.h"
#include <pthread.h>
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "../stream/frame_input.h"
#include "../stream/black_h264.h"
#include "av_driver.h"
#include "xiaotai/port/os.h"
#include "xiaotai/board_ops.h"
#include "managed_parts.h"

#include "../stream/stream_internal.h"
static atomic_uint_fast64_t fault;
#ifndef XT_JOINED_MEDIA
static atomic_uint observations;
static bool observe;
void xt_local_prepare(uint64_t g, const xiaotai_media_config_t *cfg)
{
    assert(g && cfg);
    observe = false;
}
bool xt_local_scoring(uint64_t g)
{
    return xt_local_enabled(g);
}
bool xt_local_enabled(uint64_t g)
{
    assert(g);
    return observe;
}
void xt_local_start(void) {}
xiaotai_media_status_t xt_sense_stop(uint32_t timeout)
{
    (void)timeout;
    observe = false;
    return XIAOTAI_MEDIA_OK;
}
int xt_canvas_open(uint64_t g, unsigned fps, unsigned w, unsigned h)
{
    (void)g;
    (void)fps;
    (void)w;
    (void)h;
    return -EINVAL;
}
int xt_canvas_close(void)
{
    return 0;
}
#endif
xiaotai_err_t xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)args;
    if (!strcmp(name, "media.fault")) {
        uint64_t g;
        assert(size == sizeof(g) && data);
        memcpy(&g, data, size);
        atomic_store(&fault, g);
    }
    return XIAOTAI_OK;
}

#ifndef XT_JOINED_MEDIA
void xt_listener_observe(const xt_pcm_observation_t *o)
{
    assert(o && o->pcm && o->generation);
    ++observations;
}

/* This isolated stream fixture has no decoder attached. */
int xt_ingest_jpeg(uint64_t generation, uint32_t stamp, const void *data, size_t n)
{
    (void)generation;
    (void)stamp;
    (void)data;
    (void)n;
    assert(!"unexpected image");
    return -EINVAL;
}

#endif
static atomic_int writes, opens, closes, fail_open, cameras, mic, flushes;
static atomic_bool hold_open, opening, hold_write, writing;
static unsigned raw_starts;
static int start(void)
{
    if (atomic_load(&fail_open)) {
        assert(cameras == 1); /* Camera startup was acknowledged before audio. */
        return -EBUSY;
    }
    if (hold_open) opening = true;
    for (int i = 0; i < 1000 && hold_open; ++i) xiaotai_delay_ms(3);
    assert(!hold_open);
    ++opens;
    return 0;
}
/* Simulate a loan retained by the HAL, distinct from an OEM restore error. */
static atomic_bool output_loan;
static const xiaotai_audio_output_t *real_output;
static xiaotai_audio_output_t test_output;
const xiaotai_audio_output_t *__real_xiaotai_hal_audio_output(size_t index);
static xiaotai_err_t close_with_loan(void *self)
{
    if (atomic_load(&output_loan)) return XIAOTAI_ERR_BUSY;
    return real_output->close(self);
}
const xiaotai_audio_output_t *__wrap_xiaotai_hal_audio_output(size_t index)
{
    const xiaotai_audio_output_t *device = __real_xiaotai_hal_audio_output(index);
    if (!device || index) return device;
    /* Installed by the first query before either PCM worker starts.
     * Later queries may run concurrently and must be read-only. */
    if (!real_output) {
        real_output = device;
        test_output = *device;
        test_output.close = close_with_loan;
    }
    return &test_output;
}
static atomic_int restore_error;
static int stop(void)
{
    ++closes;
    return atomic_exchange(&restore_error, 0);
}
static int flush(void)
{
    ++flushes;
    return 0;
}
enum { RING_LENGTH = 2, GAP_LENGTH = 11200 };
static atomic_uint ring_samples;
static atomic_bool check_gap;
static atomic_int sink_level, sink_peak;
static int set_volume(int v)
{
    if (v < 0 || v > 100) return -EINVAL;
    atomic_store(&sink_level, v);
    return 0;
}
static int pcm(int16_t *p, size_t cap, xt_audio_meta_t *info, int detect, int timeout_ms)
{
    assert(timeout_ms >= 0 && timeout_ms <= 40);
    (void)detect;
    assert(cap >= 320);
    xiaotai_delay_ms(20);
    int block = atomic_fetch_add(&mic, 1);
    *info = (xt_audio_meta_t){.pts_us = (uint64_t)xiaotai_time_us(), .samples = 320, .event = 1, .db = -16.f};
    for (int i = 0; i < 320; ++i) p[i] = ((i + block) % 40 > 20) ? 17000 : -17000;
    return 0;
}
#ifdef TEST_PLAYOUT_CLOCK
static atomic_uint playout_ms;
static int16_t rendered[4][320];

int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    unsigned now = playout_ms;
    return now ? (int64_t)now * 1000 : __real_xiaotai_time_us();
}
#endif
static int play(const int16_t *p, unsigned n, int gain, int ms)
{
    (void)gain;
    assert(p && n <= 320 && ms <= 100);
    if (hold_write) {
        writing = true;
        for (int i = 0; i < 2000 && hold_write; ++i) xiaotai_delay_ms(1);
        assert(!hold_write);
    }
#ifdef TEST_PLAYOUT_CLOCK
    if (playout_ms) {
        unsigned at = writes;
        assert(at < 4 && n == 320);
        memcpy(rendered[at], p, sizeof rendered[at]);
    }
#endif
    if (check_gap) {
        /* The 16 kHz test WAV has two samples. During a downlink gap the
         * speaker receives those at half amplitude, then 700 ms of zeros. */
        unsigned first = ring_samples;
        for (unsigned i = 0; i < n; ++i) {
            unsigned offset = (first + i) % (RING_LENGTH + GAP_LENGTH);
            int expected = offset == 0 ? 6144 : offset == 1 ? 8192 : 0;
            assert(p[i] == expected);
        }
        ring_samples = first + n;
    }
    int peak = 0;
    for (unsigned i = 0; i < n; ++i) {
        int magnitude = p[i] < 0 ? -(int)p[i] : p[i];
        if (magnitude > peak) peak = magnitude;
    }
    atomic_store(&sink_peak, peak);
    ++writes;
    return 0;
}
static atomic_int direction = 1;
static atomic_bool replay_idr;
static int portrait(void)
{
    return atomic_load(&direction);
}
static atomic_int camera_starts, starve_at, starve_forever, hold_close, closing_camera;
static atomic_int camera_step;
static atomic_bool requested_after_loss;
static int camera(int four_three)
{
    assert(four_three);
    ++camera_starts;
    ++cameras;
    return 0;
}
static void camera_stop(void)
{
    if (hold_close) {
        closing_camera = 1;
        for (int i = 0; i < 1000 && hold_close; i++) xiaotai_delay_ms(3);
        assert(!hold_close);
    }
    --cameras;
}
static int video(uint8_t *dst, size_t cap, xt_video_meta_t *out, int key, int timeout_ms)
{
    assert(timeout_ms >= 0 && timeout_ms <= 40);
    assert(cap >= 32);
    xiaotai_delay_ms(18);
    if (starve_forever || camera_starts == starve_at) return -EAGAIN;
    if (replay_idr) {
        const uint8_t *frame = direction ? black_720x960 : black_960x720;
        size_t bytes = direction ? sizeof(black_720x960) : sizeof(black_960x720);
        assert(cap >= bytes);
        memcpy(dst, frame, bytes);
        *out = (xt_video_meta_t){.size = bytes, .pts_us = (uint64_t)xiaotai_time_us(), .key = true};
        return 0;
    }
    int step = camera_step;
    if (step) {
        /* No frame, consumed-but-lost frame, dependent picture and
         * finally the requested recovery point are distinct results. */
        if (step == 2 || step == 6) return -EAGAIN;
        if (step == 3) {
            camera_step = 4;
            return -EOVERFLOW;
        }
        if (step >= 4 && key) requested_after_loss = true;
        if (step == 5 && !requested_after_loss) return -EAGAIN;
        memset(dst, step, 32);
        *out = (xt_video_meta_t){.size = 32, .pts_us = (uint64_t)xiaotai_time_us(), .key = step != 4};
        ++camera_step;
        return 0;
    }
    memset(dst, 0x59, 32);
    *out = (xt_video_meta_t){.size = 32, .pts_us = (uint64_t)xiaotai_time_us(), .key = true};
    return 0;
}
static int raw_start(void) { ++raw_starts; return start(); }
const xt_av_ops_t *xt_port_av(void)
{
    static const xt_av_ops_t io = {.open = start, .open_unprocessed = raw_start,
                                   .close = stop,
                                   .volume = set_volume,
                                   .read = pcm,
                                   .write = play,
                                   .flush = flush,
                                   .video_portrait = portrait,
                                   .video_open = camera,
                                   .video_close = camera_stop,
                                   .video = video};
    return &io;
}
const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static xiaotai_chip_query_t query = xiaotai_chip_query;
    static const xiaotai_board_ops_t b = {.ctx = &query,
                                          .audio_input = xiaotai_managed_mic,
                                          .audio_output = xiaotai_managed_speaker,
                                          .camera = xiaotai_managed_camera};
    return &b;
}
static const xiaotai_media_audio_pair_t opus_pair = {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET};
static const xiaotai_media_config_t duplex = {
    .capture = true, .transmit = true, .playback = true, .decode_audio = true};
static const xiaotai_media_config_t receive = {.capture = true, .playback = true, .decode_audio = true};
static const xiaotai_media_config_t video_cfg = {
    .capture = true, .transmit = true, .playback = true, .decode_audio = true, .video = XIAOTAI_VIDEO_H264};
static xiaotai_media_status_t reserve(uint64_t g, const xiaotai_media_config_t *cfg)
{
    return xiaotai_media_prepare_profile(g, cfg, XIAOTAI_PLAYBACK_DEFAULT,
                                         cfg->video ? XIAOTAI_H264_HD_PORTRAIT : XIAOTAI_H264_LIVE);
}
static bool progress(uint64_t g, bool end)
{
    uint64_t completed = 99;
    bool done = false;
    assert(!xiaotai_media_playback_progress(g, end, &done, &completed) && !completed);
    return done;
}
static void *resume_close(void *ignored)
{
    (void)ignored;
    xiaotai_delay_ms(35);
    assert(cameras == 1 && closing_camera);
    hold_close = false;
    return NULL;
}
/* No frame pointer escapes a synchronous callback. Retain a test-owned
 * copy so the producer is free to reuse its storage immediately. */
static unsigned char copy[256 * 1024];
static xiaotai_media_frame_t taken;
static unsigned received;
static uint64_t expected_generation;
static xiaotai_frame_result_t next_result;
static xiaotai_frame_result_t consume(uint64_t generation, const xiaotai_media_frame_t *frame)
{
    assert(generation == expected_generation && frame && frame->data && frame->size && frame->size <= sizeof copy);
    ++received;
    memcpy(copy, frame->data, frame->size);
    taken = *frame;
    taken.data = copy;
    return next_result;
}
static xiaotai_media_frame_t take(bool picture)
{
    unsigned previous = received;
    for (int i = 0; i < 500; ++i) {
        xiaotai_frame_result_t rc =
            xiaotai_media_take(expected_generation, picture ? XIAOTAI_FRAME_VIDEO : XIAOTAI_FRAME_AUDIO, consume);
        if (received != previous) {
            assert(received == previous + 1 && rc == next_result);
            assert(picture ? taken.format == XIAOTAI_FRAME_H264 : !taken.key);
            return taken;
        }
        assert(rc == XIAOTAI_FRAME_AGAIN);
        xiaotai_delay_ms(4);
    }
    assert(!"missing outgoing frame");
    return (xiaotai_media_frame_t){0};
}
static void *during_start(void *context)
{
    xiaotai_media_frame_t *packet = context;
    for (int i = 0; i < 1000 && !opening; i++) xiaotai_delay_ms(2);
    assert(opening);
    assert(xiaotai_media_submit(41, packet) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_submit(42, packet) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_take(42, XIAOTAI_FRAME_AUDIO, consume) == XIAOTAI_FRAME_INACTIVE);
    hold_open = false;
    return NULL;
}

static void realtime_pressure(void)
{
    assert(xiaotai_media_set_output(30, false) == XIAOTAI_MEDIA_OK);
    assert(!reserve(44, &receive));
    assert(!xiaotai_media_start(44));
    unsigned char data[160] = {0};
    xiaotai_media_frame_t frame = {.data = data, .size = sizeof data, .format = XIAOTAI_FRAME_PCMA};
    hold_write = true;
    assert(xiaotai_media_submit(44, &frame) == XIAOTAI_FRAME_OK);
    for (int i = 0; i < 500 && !writing; ++i) xiaotai_delay_ms(2);
    assert(writing);
    /* One slot is being played. A ninth arrival must displace a waiter. */
    for (unsigned i = 2; i <= 9; ++i) {
        memset(data, (int)i, sizeof data);
        assert(xiaotai_media_submit(44, &frame) == XIAOTAI_FRAME_OK);
    }
    hold_write = false;
    assert(!xiaotai_media_stop(44, 0));
    puts("stream: live ingress keeps the newest audio while the sink holds a frame");
}

static void camera_loss(void)
{
    assert(xiaotai_media_set_output(30, false) == XIAOTAI_MEDIA_OK);
    expected_generation = 46;
    camera_step = 1;
    starve_forever = 0;
    assert(!reserve(46, &video_cfg));
    assert(!xiaotai_media_start(46));
    xiaotai_media_frame_t f = take(true);
    assert(f.key && f.data[0] == 1 && camera_step == 2);
    camera_step = 3;
    f = take(true);
    assert(f.key && f.data[0] == 5 && requested_after_loss);
    assert(!xiaotai_media_stop(46, 0));
    camera_step = 0;
    puts("stream: a consumed camera error drops dependent pictures until a fresh key");
}

#ifdef TEST_PLAYOUT_CLOCK
/* Wait only for the worker to return its loans, without advancing the DAC
 * clock. Observe the public progress result separately from this barrier. */
static void wait_accepted(unsigned count)
{
    media_session_t *session;
    assert(!xt_stream_lock(&session) && session);
    Stream *io = session->stream;
    media_unlock();
    for (int i = 0; i < 1000; ++i) {
        if ((unsigned)writes == count && !atomic_load(&io->rx.samples) && !atomic_load(&io->playing)) return;
        xiaotai_delay_ms(2);
    }
    assert(!"playback worker did not retire the expected frames");
}

static void playback_tail(void)
{
    const uint64_t g = 1;
    const xiaotai_media_audio_pair_t fixed = {XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K};
    playout_ms = 1000;
    assert(!xiaotai_media_set_output(100, false));
    assert(!xiaotai_media_prepare_audio_profile(g, &duplex, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE, fixed));
    assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!xiaotai_media_start(g));
    expected_generation = g;
    xiaotai_media_frame_t up = take(false);
    assert(up.format == XIAOTAI_FRAME_ALAW_16K && up.size == 320);
    for (size_t i = 0; i < up.size; ++i) assert(up.data[i] == 0xd5);
    assert(!progress(g, false));

    int error;
    OpusEncoder *enc = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &error);
    assert(enc && error == OPUS_OK);
    OpusDecoder *ref = opus_decoder_create(16000, 1, &error);
    assert(ref && error == OPUS_OK);
    int16_t expected[4][320];
    uint8_t bytes[4][320];
    xiaotai_media_frame_t frames[4];
    for (unsigned i = 0; i < 4; ++i) {
        int16_t pcm[320];
        for (unsigned j = 0; j < 320; ++j) pcm[j] = (j / (8 + 3 * i)) % 2 ? 8000 : -8000;
        int n = opus_encode(enc, pcm, 320, bytes[i], sizeof bytes[i]);
        assert(n > 0 && opus_decode(ref, bytes[i], n, expected[i], 320, 0) == 320);
        if (i) assert(memcmp(expected[i - 1], expected[i], sizeof expected[i]));
        frames[i] = (xiaotai_media_frame_t){.format = XIAOTAI_FRAME_OPUS_16K, .data = bytes[i],
                                           .size = (size_t)n, .timestamp_ms = 20 * i};
    }
    opus_decoder_destroy(ref);
    opus_encoder_destroy(enc);

    /* One write in flight and a second packet still queued at end. */
    hold_write = true;
    assert(xiaotai_media_submit(g, &frames[0]) == XIAOTAI_FRAME_OK);
    assert(xiaotai_media_submit(g, &frames[1]) == XIAOTAI_FRAME_OK);
    assert(!progress(g, true));
    for (int i = 0; i < 500 && !writing; ++i) xiaotai_delay_ms(2);
    assert(writing && !writes);

    /* Re-sealing after a late packet must preserve both predecessors. */
    assert(xiaotai_media_submit(g, &frames[2]) == XIAOTAI_FRAME_OK);
    assert(!progress(g, true));
    hold_write = false;
    wait_accepted(3);
    assert(!memcmp(rendered, expected, 3 * sizeof expected[0]));
    playout_ms = 1059;
    assert(!progress(g, false));
    playout_ms = 1060;
    assert(progress(g, false));

    assert(xiaotai_media_submit(g, &frames[3]) == XIAOTAI_FRAME_OK);
    /* Packet four arrived after drain. Let the burst prebuffer expire and
     * play the last sample. No end from the previous burst may survive. */
    assert(!progress(g, false));
    playout_ms = 2060;
    wait_accepted(4);
    assert(!memcmp(rendered[3], expected[3], sizeof expected[3]));
    playout_ms = 2080;
    assert(!progress(g, false));
    assert(progress(g, true));
    up = take(false);
    assert(up.size == 320 && up.data[0] == 0xd5);
    assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF));
    up = take(false);
    assert(up.size == 320 && up.data[0] != 0xd5);
    assert(!xiaotai_media_stop(g, 0));
    assert(opens == closes);
    puts("stream: queued Opus order, last playout tick and late admission after drain passed");
}
#endif

static void fixed_audio(void)
{
    const xiaotai_media_audio_pair_t fixed = {XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K};
    assert(!xiaotai_media_set_output(40, false));
    assert(!xiaotai_media_prepare_audio_profile(49, &duplex, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE, fixed));
    assert(!xiaotai_media_start(49));
    expected_generation = 49;
    xiaotai_media_frame_t up = take(false);
    assert(up.format == XIAOTAI_FRAME_ALAW_16K && up.size == 320);
    /* pcm() supplies eight complete periods at any capture phase. Check
     * both G.711 codes (+/-17000) and the duty cycle, including the tail. */
    unsigned positive = 0;
    for (size_t i = 0; i < up.size; ++i) {
        assert(up.data[i] == 0xa5 || up.data[i] == 0x25);
        positive += up.data[i] == 0xa5;
    }
    assert(positive == 8 * 19);
    assert(xiaotai_media_submit(49, &up) == XIAOTAI_FRAME_INVALID);
    up.format = XIAOTAI_FRAME_PCMA;
    assert(xiaotai_media_submit(49, &up) == XIAOTAI_FRAME_INVALID);

    /* Use a real, non-silent packet as well as a short DTX packet.
     * Both must decode to one 20 ms period, unlike the two-frame packet. */
    int error;
    OpusEncoder *encoder = opus_encoder_create(16000, 1, OPUS_APPLICATION_VOIP, &error);
    assert(encoder && error == OPUS_OK);
    int16_t samples[320];
    for (unsigned i = 0; i < 320; ++i) samples[i] = (i % 40 < 20) ? 8000 : -8000;
    uint8_t encoded[320];
    int size = opus_encode(encoder, samples, 320, encoded, sizeof encoded);
    opus_encoder_destroy(encoder);
    /* A valid Opus packet can have exactly the same length as the uplink. */
    assert(size > 0 && opus_packet_pad(encoded, size, sizeof encoded) == OPUS_OK);
    const uint8_t dtx[] = {0xf8, 0xff, 0xfe};
    const uint8_t two[] = {0xf9, 0xff, 0xfe, 0xff, 0xfe};
    const uint8_t short_frame[] = {0xf0, 0xff, 0xfe}; /* 10 ms */
    const uint8_t stereo[] = {0xfc, 0xff, 0xfe};
    xiaotai_media_frame_t down = {.format = XIAOTAI_FRAME_OPUS_16K, .data = short_frame, .size = sizeof short_frame};
    int before = writes;
    assert(xiaotai_media_submit(49, &down) == XIAOTAI_FRAME_INVALID);
    down.data = stereo;
    down.size = sizeof stereo;
    assert(xiaotai_media_submit(49, &down) == XIAOTAI_FRAME_INVALID);
    down.data = two;
    down.size = sizeof two;
    assert(xiaotai_media_submit(49, &down) == XIAOTAI_FRAME_INVALID);
    down.data = dtx;
    down.size = sizeof dtx;
    assert(xiaotai_media_submit(49, &down) == XIAOTAI_FRAME_OK);
    down.data = encoded;
    down.size = sizeof encoded;
    down.timestamp_ms = 20;
    assert(xiaotai_media_submit(49, &down) == XIAOTAI_FRAME_OK);
    (void)progress(49, true);
    for (int i = 0; i < 500 && !progress(49, false); ++i) xiaotai_delay_ms(4);
    assert(progress(49, false) && writes == before + 2 && sink_peak > 0);
    xiaotai_media_diagnostics_t diag;
    assert(!xiaotai_media_get_diagnostics(49, &diag) && diag.decoded_samples == 640);
    assert(!xiaotai_media_stop(49, 0));

    assert(!reserve(50, &duplex));
    assert(!xiaotai_media_start(50));
    expected_generation = 50;
    up = take(false);
    assert(up.format == XIAOTAI_FRAME_PCMA && up.size == 160);
    assert(xiaotai_media_submit(49, &down) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_submit(50, &down) == XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_submit(50, &up) == XIAOTAI_FRAME_OK);
    (void)progress(50, true);
    for (int i = 0; i < 500 && !progress(50, false); ++i) xiaotai_delay_ms(4);
    assert(progress(50, false));
    assert(!xiaotai_media_get_diagnostics(50, &diag) && diag.decoded_samples == 320);
    assert(!xiaotai_media_stop(50, 0));
    puts("stream: fixed A-law/Opus periods drain and reopen with default PCMA");
}

static void tagged_audio(void)
{
    const xiaotai_media_audio_pair_t tagged = {XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS};
    assert(!xiaotai_media_prepare_audio_profile(48, &receive, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE, tagged));
    assert(!xiaotai_media_start(48));
    const uint8_t noise[] = {0xf8, 0xff, 0xfe};
    uint8_t alaw[XIAOTAI_PCMA_DOWN_MAX + 1] = {0};
    xiaotai_media_frame_t frame = {.format = XIAOTAI_FRAME_PCMA, .data = alaw, .size = sizeof alaw};
    assert(xiaotai_media_submit(48, &frame) == XIAOTAI_FRAME_INVALID);
    frame.size = 160;
    frame.format = XIAOTAI_FRAME_ALAW_16K;
    assert(xiaotai_media_submit(48, &frame) == XIAOTAI_FRAME_INVALID);
    int before = writes;
    for (unsigned i = 0; i < 4; ++i) {
        frame.format = (i & 1) ? XIAOTAI_FRAME_PCMA : XIAOTAI_FRAME_OPUS_16K;
        frame.data = (i & 1) ? alaw : noise;
        frame.size = (i & 1) ? 160 : sizeof noise;
        frame.timestamp_ms = i * 20;
        assert(xiaotai_media_submit(48, &frame) == XIAOTAI_FRAME_OK);
    }
    (void)progress(48, true);
    for (int i = 0; i < 500 && !progress(48, false); i++) xiaotai_delay_ms(4);
    assert(progress(48, false) && writes == before + 4);
    assert(!xiaotai_media_stop(48, 0));
}

static void sender_pauses(void)
{
    assert(xiaotai_media_set_output(40, false) == XIAOTAI_MEDIA_OK);
    assert(!xiaotai_media_prepare_audio_profile(47, &receive, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE, opus_pair));
    const uint8_t data[] = {0xf8, 0xff, 0xfe};
    xiaotai_media_frame_t packet = {.format = XIAOTAI_FRAME_OPUS_16K, .data = data, .size = sizeof data};
    assert(!xiaotai_media_start(47));
    int before = writes;
    /* The timeline wraps after this 20 ms packet. The next starts 60 ms
     * later. Arrival time must remain local for the playout gate. */
    packet.timestamp_ms = UINT32_MAX - 19;
    assert(xiaotai_media_submit(47, &packet) == XIAOTAI_FRAME_OK);
    packet.timestamp_ms = 60;
    assert(xiaotai_media_submit(47, &packet) == XIAOTAI_FRAME_OK);
    (void)progress(47, true);
    for (int i = 0; i < 500 && !progress(47, false); i++) xiaotai_delay_ms(4);
    assert(progress(47, false) && writes == before + 5);
    packet.timestamp_ms = 9000;
    assert(xiaotai_media_submit(47, &packet) == XIAOTAI_FRAME_OK);
    (void)progress(47, true);
    for (int i = 0; i < 500 && !progress(47, false); i++) xiaotai_delay_ms(4);
    assert(progress(47, false) && writes == before + 6);
    assert(!xiaotai_media_stop(47, 0));
    puts("stream: sender pauses survive wrap and reset before a new round");
}

static void camera_ownership(void)
{
    const xiaotai_camera_t *a = xiaotai_hal_camera(0);
    const xiaotai_camera_mode_t mode = {.width = 720, .height = 960, .fps = 15, .format = XIAOTAI_CAMERA_H264};
    assert(a && !a->set_power(a->self, true));
    xiaotai_camera_mode_t wrong = mode;
    wrong.width = 960;
    wrong.height = 720;
    assert(a->open(a->self, &wrong) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!a->close(a->self) && !a->open(a->self, &mode));
    assert(xiaotai_media_set_output(30, false) == XIAOTAI_MEDIA_OK);
    starve_forever = 0;
    assert(!reserve(45, &video_cfg));
    assert(xiaotai_media_start(45) != XIAOTAI_MEDIA_OK);
    assert(!xiaotai_media_stop(45, 0));
    xiaotai_camera_frame_t frame;
    assert(cameras == 1 && !a->borrow(a->self, &frame));
    assert(frame.width == mode.width && frame.height == mode.height);
    assert(!a->release(a->self, &frame) && !a->close(a->self));
    assert(!a->set_power(a->self, false) && cameras == 0);
    puts("stream: failed acquisition leaves the incumbent camera running");
}

static void active_gap(uint64_t g)
{
    const xiaotai_media_audio_pair_t fixed = {XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K};
    const uint8_t dtx[] = {0xf8, 0xff, 0xfe};
    xiaotai_media_frame_t frame = {.format = XIAOTAI_FRAME_OPUS_16K, .data = dtx, .size = sizeof dtx};
    assert(!xiaotai_media_set_output(100, false));
    assert(!xiaotai_media_prepare_audio_profile(g, &duplex, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE, fixed));
    assert(!xiaotai_media_start(g));

    /* End before device acceptance must not drain the outstanding write. */
    int before = writes;
    writing = false;
    hold_write = true;
    assert(xiaotai_media_submit(g, &frame) == XIAOTAI_FRAME_OK);
    assert(!progress(g, true));
    for (int i = 0; i < 500 && !writing; ++i) xiaotai_delay_ms(2);
    assert(writing && !progress(g, true));
    frame.timestamp_ms = 20;
    assert(xiaotai_media_submit(g, &frame) == XIAOTAI_FRAME_OK);
    hold_write = false;
    for (int i = 0; i < 500 && writes < before + 2; ++i) xiaotai_delay_ms(2);
    assert(writes == before + 2);

    const unsigned two_rings = 2 * RING_LENGTH + GAP_LENGTH;
    ring_samples = 0;
    check_gap = true;
    assert(!xiaotai_media_mix_start(g, 2, 9, 700));
    assert(!xiaotai_media_mix_cancel(g, 1));
    assert(xiaotai_media_mix_cancel(g - 1, 2) == XIAOTAI_MEDIA_STATE);
    for (int i = 0; i < 1500 && ring_samples < two_rings; ++i) xiaotai_delay_ms(2);
    assert(ring_samples >= two_rings);
    check_gap = false;

    /* The late packet reopened the burst. Neither a stale end nor prompt
     * completion seals it. A fresh end can drain while the ring repeats. */
    bool drained = true;
    uint64_t completed = 99;
    assert(xiaotai_media_playback_progress(g - 1, true, &drained, &completed) == XIAOTAI_MEDIA_STATE);
    assert(drained && completed == 99);
    assert(!xiaotai_media_playback_progress(g, false, &drained, &completed) && !drained && completed == 2);
    assert(!xiaotai_media_playback_progress(g, true, &drained, &completed) && drained && completed == 2);
    assert(!xiaotai_media_mix_cancel(g, 2));
    assert(xiaotai_media_mix_start(g, 2, 9, 700) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_playback_progress(g, false, &drained, &completed) && drained && completed == 2);
    assert(!xiaotai_media_stop(g, 0));
    assert(opens == closes);
    puts("stream: active 700 ms ring gap, late packet, stale end and sealed drain passed");
}

static void prompt_audio(void)
{
    uint8_t wav[48] = {'R', 'I', 'F', 'F', 40,  0,   0,   0,   'W',  'A',  'V', 'E', 'f', 'm',  't', ' ',
                       16,  0,   0,   0,   1,   0,   1,   0,   0x80, 0x3e, 0,   0,   0,   0x7d, 0,   0,
                       2,   0,   16,  0,   'd', 'a', 't', 'a', 4,    0,    0,   0,   0,   48,   0,   64};
    uint64_t g = UINT64_C(0x100000300);
    assert(!xiaotai_media_load_prompt(9, wav, sizeof wav));
    /* Two one-sample blocks. A failed first write must replay the first
     * sample, even when the next write succeeds. */
    media_mix_t trial = {.read = rec_speech_pcm, .mixing = true, .prompt = 1, .gap_ms = 100};
    assert(!rec_speech_wav_parse(wav, sizeof wav, &trial.audio));
    int16_t pcm = 0;
    assert(xt_mix_block(&trial, &pcm, 1) && pcm);
    const int16_t first = pcm;
    xt_mix_done(&trial, false);
    pcm = 0;
    assert(xt_mix_block(&trial, &pcm, 1) && pcm == first);
    xt_mix_done(&trial, true);
    assert(!trial.completed);
    pcm = 0;
    assert(xt_mix_block(&trial, &pcm, 1) && pcm && pcm != first);
    xt_mix_done(&trial, true);
    assert(trial.completed == 1 && trial.gap_left == 1600);
    assert(xt_mix_block(&trial, &pcm, 1));
    xt_mix_done(&trial, false);
    assert(trial.gap_left == 1600);
    memset(wav, 0, sizeof wav);
    assert(xiaotai_media_load_prompt(10, wav, sizeof wav) != XIAOTAI_MEDIA_OK);
    int before = writes;
    assert(!xiaotai_media_play_prompt(9));
    assert(writes > before && opens == closes);
    before = writes;
    assert(!xiaotai_media_prompt_start(1, 9, &(xiaotai_media_prompt_options_t){.gap_ms = 700}));
    for (int i = 0; i < 500 && writes == before; i++) xiaotai_delay_ms(2);
    assert(writes > before);
    assert(!xiaotai_media_prompt_cancel(1) && opens == closes);
    active_gap(g - 1);
    /* A prompt may use the speaker but cannot enable input. */
    xiaotai_media_config_t output = {.decode_audio = true, .playback = true};
    int inputs = mic;
    assert(!reserve(g, &output) && !xiaotai_media_start(g));
    assert(xiaotai_media_mix_start(g, 1, 8, 0) == XIAOTAI_MEDIA_UNSUPPORTED);
    assert(!xiaotai_media_mix_start(g, 1, 9, 40));
    assert(!xiaotai_media_mix_start(g, 1, 9, 40));
    assert(xiaotai_media_mix_start(g, 1, 9, 0) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_mix_start(g, 2, 9, 40) == XIAOTAI_MEDIA_BUSY);
    assert(xiaotai_media_load_prompt(0, NULL, 0) == XIAOTAI_MEDIA_BUSY);
    bool done = false;
    uint64_t completed = 0;
    for (int i = 0; i < 400 && !completed; i++) {
        assert(!xiaotai_media_playback_progress(g, false, &done, &completed));
        xiaotai_delay_ms(2);
    }
    assert(!done && completed == 1);
    assert(!xiaotai_media_playback_progress(g, true, &done, &completed) && done && completed == 1);
    assert(!xiaotai_media_flush_playback(g));
    assert(!xiaotai_media_playback_progress(g, false, &done, &completed) && !done && completed == 1);
    assert(xiaotai_media_mix_cancel(g, 2) == XIAOTAI_MEDIA_INVALID);
    assert(!xiaotai_media_mix_cancel(g, 1));
    assert(xiaotai_media_mix_start(g, 1, 9, 40) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_mix_start(g, 2, 9, 0));
    assert(!xiaotai_media_mix_cancel(g, 1));
    assert(!xiaotai_media_mix_cancel(g, 2));
    assert(!xiaotai_media_load_prompt(0, NULL, 0));
    assert(!xiaotai_media_stop(g, 50));
    assert(mic == inputs && opens == closes);
    assert(xiaotai_media_play_prompt(9) == XIAOTAI_MEDIA_UNSUPPORTED);
    puts("stream: prompt copies, isolated playback, mix retirement and drain passed");
}

static void camera_geometry(void)
{
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    uint64_t g = UINT64_C(0x100000302);
    replay_idr = true;
    for (int orientation = -1; orientation <= 1; ++orientation) {
        direction = orientation;
        for (int rotated = 0; rotated <= 1; ++rotated, ++g) {
            xiaotai_h264_profile_t profile = rotated ? XIAOTAI_H264_HD_PORTRAIT : XIAOTAI_H264_HD_STANDARD;
            int before = camera_starts;
            xiaotai_media_status_t rc = xiaotai_media_prepare_profile(g, &cfg, 0, profile);
            if (orientation != rotated) {
                assert(rc == XIAOTAI_MEDIA_UNSUPPORTED && camera_starts == before);
                continue;
            }
            assert(!rc && !xiaotai_media_start(g));
            expected_generation = g;
            const uint8_t *idr = rotated ? black_720x960 : black_960x720;
            size_t length = rotated ? sizeof(black_720x960) : sizeof(black_960x720);
            for (int hide = 0; hide < 3; ++hide) {
                xiaotai_media_camera_gate_t gate = hide == 1 ? XIAOTAI_MEDIA_CAMERA_BLACK : XIAOTAI_MEDIA_CAMERA_LIVE;
                if (hide) assert(!xiaotai_media_set_inputs(g, false, gate));
                xiaotai_media_frame_t frame = take(true);
                assert(frame.key && frame.size == length && !memcmp(frame.data, idr, length));
                assert(cameras == (hide != 1));
            }
            assert(!xiaotai_media_stop(g, 0) && !cameras);
        }
    }
    replay_idr = false;
    puts("stream: unknown, landscape and portrait crossed with both profiles, including privacy transitions");
}

static void camera_black(void)
{
    const xiaotai_media_config_t only = {.video = XIAOTAI_VIDEO_H264};
    uint64_t g = UINT64_C(0x100000301);
    int previous = camera_starts;
    assert(!reserve(g, &only));
    assert(xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_BLACK) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_BLACK));
    assert(!xiaotai_media_start(g));
    expected_generation = g;
    xiaotai_media_frame_t pic = take(true);
    assert(pic.key && pic.size == sizeof(black_720x960) && !memcmp(pic.data, black_720x960, pic.size));
    assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!xiaotai_media_stop(g, 0));
    assert(camera_starts == previous && !cameras);
    puts("stream: private start never opened a camera");
}

typedef struct {
    uint64_t g;
    bool silence;
    xiaotai_media_camera_gate_t gate;
    xiaotai_media_status_t status;
    atomic_bool done;
} inputs_call_t;

static _Thread_local unsigned waiter;
static bool dual_wait;

static void *run_set_inputs(void *arg)
{
    inputs_call_t *call = arg;
    if (dual_wait) waiter = 1;
    call->status = xiaotai_media_set_inputs(call->g, call->silence, call->gate);
    atomic_store(&call->done, true);
    return NULL;
}

typedef struct {
    uint64_t g;
    xiaotai_media_status_t status;
    atomic_bool done;
} stop_call_t;

static void *run_stop(void *arg)
{
    stop_call_t *call = arg;
    call->status = xiaotai_media_stop(call->g, 0);
    atomic_store(&call->done, true);
    return NULL;
}

static atomic_bool audio_sink_entered, audio_sink_hold;
static xiaotai_frame_result_t hold_audio_sink(uint64_t g, const xiaotai_media_frame_t *frame)
{
    assert(g == expected_generation && frame && frame->data && frame->size);
    atomic_store(&audio_sink_entered, true);
    for (int i = 0; i < 1000 && atomic_load(&audio_sink_hold); ++i) xiaotai_delay_ms(2);
    assert(!atomic_load(&audio_sink_hold));
    return XIAOTAI_FRAME_OK;
}

static void *run_audio_take(void *arg)
{
    uint64_t g = *(uint64_t *)arg;
    for (int i = 0; i < 500; ++i) {
        xiaotai_frame_result_t rc = xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, hold_audio_sink);
        if (rc == XIAOTAI_FRAME_OK) return NULL;
        assert(rc == XIAOTAI_FRAME_AGAIN);
        xiaotai_delay_ms(4);
    }
    assert(!"missing audio frame for hold sink");
    return NULL;
}

/* Issue #819: stream set_inputs must guard inputs_changing so concurrent stop
 * waits instead of freeing the session while set_inputs is paused. */
static void inputs_stop_concurrency(void)
{
    /* 1. Camera off + mute concurrently with stop while camera_close blocks. */
    uint64_t g = UINT64_C(0x100000310);
    assert(xiaotai_media_set_output(30, false) == XIAOTAI_MEDIA_OK);
    assert(!reserve(g, &video_cfg) && !xiaotai_media_start(g));
    expected_generation = g;
    (void)take(true);
    assert(cameras == 1);
    hold_close = 1;
    closing_camera = 0;
    inputs_call_t toggle = {.g = g, .silence = true, .gate = XIAOTAI_MEDIA_CAMERA_OFF};
    stop_call_t stop_call = {.g = g};
    pthread_t t_toggle, t_stop;
    assert(!pthread_create(&t_toggle, NULL, run_set_inputs, &toggle));
    for (int i = 0; i < 600 && !closing_camera; ++i) xiaotai_delay_ms(4);
    assert(closing_camera && !atomic_load(&toggle.done));
    assert(xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_LIVE) == XIAOTAI_MEDIA_BUSY);
    assert(!pthread_create(&t_stop, NULL, run_stop, &stop_call));
    xiaotai_delay_ms(30);
    assert(!atomic_load(&stop_call.done));
    hold_close = 0;
    assert(!pthread_join(t_toggle, NULL) && !pthread_join(t_stop, NULL));
    assert(toggle.status == XIAOTAI_MEDIA_OK && stop_call.status == XIAOTAI_MEDIA_OK && !cameras);

    /* 2. Audio-only mute concurrently with stop while audio sink is busy. */
    g = UINT64_C(0x100000311);
    assert(!reserve(g, &video_cfg) && !xiaotai_media_start(g));
    expected_generation = g;
    atomic_store(&audio_sink_entered, false);
    atomic_store(&audio_sink_hold, true);
    pthread_t t_take;
    assert(!pthread_create(&t_take, NULL, run_audio_take, &g));
    for (int i = 0; i < 600 && !atomic_load(&audio_sink_entered); ++i) xiaotai_delay_ms(4);
    assert(atomic_load(&audio_sink_entered));
    toggle = (inputs_call_t){.g = g, .silence = true, .gate = XIAOTAI_MEDIA_CAMERA_LIVE};
    stop_call = (stop_call_t){.g = g};
    assert(!pthread_create(&t_toggle, NULL, run_set_inputs, &toggle));
    int busy_seen = 0;
    for (int i = 0; i < 200; ++i) {
        if (xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_LIVE) == XIAOTAI_MEDIA_BUSY) {
            busy_seen = 1;
            break;
        }
        xiaotai_delay_ms(2);
    }
    assert(busy_seen && !atomic_load(&toggle.done));
    assert(!pthread_create(&t_stop, NULL, run_stop, &stop_call));
    xiaotai_delay_ms(30);
    assert(!atomic_load(&stop_call.done));
    atomic_store(&audio_sink_hold, false);
    assert(!pthread_join(t_take, NULL) && !pthread_join(t_toggle, NULL) && !pthread_join(t_stop, NULL));
    assert(toggle.status == XIAOTAI_MEDIA_OK && stop_call.status == XIAOTAI_MEDIA_OK && !cameras);
    puts("stream: concurrent set_inputs and stop serialized without UAF");
}

#ifdef TEST_CAMERA_WAKE
static xiaotai_signal_t waiting, blocked[2], proceed[2], consumed[2];

static void *hangup(void *arg)
{
    uint64_t g = *(uint64_t *)arg;
    waiter = 2;
    assert(!xiaotai_media_set_capture(g, false));
    assert(!xiaotai_media_stop(g, 0));
    return NULL;
}

/* Both calls wait for the same silent loan. Hold each immediately before
 * consuming the notification, then force each order without another frame. */
static void unmute_hangup(unsigned first)
{
    uint64_t g = expected_generation = 1;
    const xiaotai_media_config_t audio = {.capture = true, .transmit = true};
    assert(!reserve(g, &audio));
    assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!xiaotai_media_start(g));
    for (unsigned i = 0; i < 2; ++i) {
        assert(!xiaotai_signal_init(&blocked[i]));
        assert(!xiaotai_signal_init(&proceed[i]));
        assert(!xiaotai_signal_init(&consumed[i]));
    }
    dual_wait = true;
    atomic_store(&audio_sink_hold, true);
    pthread_t take_thread, toggle_thread, stop_thread;
    assert(!pthread_create(&take_thread, NULL, run_audio_take, &g));
    for (int i = 0; i < 500 && !atomic_load(&audio_sink_entered); ++i) xiaotai_delay_ms(2);
    assert(atomic_load(&audio_sink_entered));
    inputs_call_t toggle = {.g = g, .gate = XIAOTAI_MEDIA_CAMERA_OFF};
    assert(!pthread_create(&toggle_thread, NULL, run_set_inputs, &toggle));
    assert(xiaotai_signal_take(&blocked[0], 1000));
    assert(!pthread_create(&stop_thread, NULL, hangup, &g));
    assert(xiaotai_signal_take(&blocked[1], 1000));
    atomic_store(&audio_sink_hold, false);
    assert(!pthread_join(take_thread, NULL));
    for (unsigned i = 0; i < 2; ++i) {
        unsigned next = first ^ i;
        xiaotai_signal_give(&proceed[next]);
        assert(xiaotai_signal_take(&consumed[next], 2000));
    }
    assert(!pthread_join(toggle_thread, NULL) && !pthread_join(stop_thread, NULL));
    assert(toggle.status == XIAOTAI_MEDIA_OK && !cameras);
    assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, hold_audio_sink) == XIAOTAI_FRAME_INACTIVE);
    for (unsigned i = 0; i < 2; ++i) {
        xiaotai_signal_deinit(&blocked[i]);
        xiaotai_signal_deinit(&proceed[i]);
        xiaotai_signal_deinit(&consumed[i]);
    }
}
static atomic_bool probe_black;
bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *sig, uint32_t ms)
{
    if (waiter && ms == XIAOTAI_WAIT_FOREVER) {
        unsigned i = waiter - 1;
        waiter = 0;
        xiaotai_signal_give(&blocked[i]);
        assert(__real_xiaotai_signal_take(&proceed[i], 3000));
        assert(__real_xiaotai_signal_take(sig, 1000));
        xiaotai_signal_give(&consumed[i]);
        return true;
    }
    if (sig != &waiting && ms && ms < 100 && atomic_exchange(&probe_black, false)) {
        xiaotai_signal_give(&waiting);
        assert(__real_xiaotai_signal_take(sig, 3000));
        return true;
    }
    return __real_xiaotai_signal_take(sig, ms);
}
#endif

int main(int argc, char **argv)
{
    assert(!xiaotai_hal_init());
#ifdef TEST_PLAYOUT_CLOCK
    if (argc == 2 && !strcmp(argv[1], "tail")) {
        playback_tail();
        return 0;
    }
#endif
#ifdef TEST_CAMERA_WAKE
    if (argc == 2 && (!strcmp(argv[1], "unmute_first") || !strcmp(argv[1], "hangup_first"))) {
        unmute_hangup(!strcmp(argv[1], "hangup_first"));
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "wake")) {
        assert(!xiaotai_signal_init(&waiting));
        const xiaotai_media_config_t only = {.video = XIAOTAI_VIDEO_H264};
        for (uint64_t g = 1; g <= 8; ++g) {
            assert(!reserve(g, &only));
            assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_BLACK));
            atomic_store(&probe_black, true);
            assert(!xiaotai_media_start(g));
            assert(xiaotai_signal_take(&waiting, 1000));
            if (g % 2) assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF));
            assert(!xiaotai_media_stop(g, 0) && !cameras);
        }
        xiaotai_signal_deinit(&waiting);
        return 0;
    }
#else
    (void)argc;
    (void)argv;
#endif
    xiaotai_media_video_capabilities_t caps;
    assert(xiaotai_media_get_video_capabilities(NULL) == XIAOTAI_MEDIA_INVALID);
    assert(!xiaotai_media_get_video_capabilities(&caps) && caps.up_mask == (1u << XIAOTAI_VIDEO_H264));
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_H264);
    const xiaotai_media_audio_pair_t invalid[] = {{XIAOTAI_AUDIO_UP_PCMA_8K, XIAOTAI_AUDIO_DOWN_OPUS_16K},
                                                  {XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_PCMA_8K},
                                                  {XIAOTAI_AUDIO_UP_ALAW_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K_PACKET},
                                                  {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_TAGGED_PCMA_OR_OPUS},
                                                  {XIAOTAI_AUDIO_UP_OPUS_16K, XIAOTAI_AUDIO_DOWN_OPUS_16K},
                                                  {99, 0},
                                                  {0, 99}};
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        assert(xiaotai_media_prepare_audio_profile(i + 1, &duplex, 0, 0, invalid[i]) == XIAOTAI_MEDIA_INVALID);
        assert(xiaotai_media_start(i + 1) == XIAOTAI_MEDIA_STATE);
    }
    const xiaotai_media_config_t uplink_only = {.video = XIAOTAI_VIDEO_H264};
    const xiaotai_media_config_t downlink_only = {.down_video = XIAOTAI_VIDEO_MJPEG};
    assert(xiaotai_media_prepare_audio_profile(8, &uplink_only, 0, XIAOTAI_H264_HD_PORTRAIT, opus_pair) ==
           XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prepare_audio_profile(9, &downlink_only, 0, XIAOTAI_H264_LIVE, opus_pair) ==
           XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prepare_profile(10, &video_cfg, 0, XIAOTAI_H264_VOIP + 1) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prepare_profile(11, &video_cfg, 0, XIAOTAI_H264_VOIP) == XIAOTAI_MEDIA_UNSUPPORTED);
    assert(xiaotai_media_prepare_profile(12, &duplex, 0, XIAOTAI_H264_HD_PORTRAIT) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prepare_profile(13, &(xiaotai_media_config_t){.capture = true}, XIAOTAI_PLAYBACK_CONTINUOUS,
                                         0) == XIAOTAI_MEDIA_INVALID);
    unsigned level = 77;
    bool muted = false;
    assert(xiaotai_media_request_key(41) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_set_output(101, true) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_get_output(NULL, &muted) == XIAOTAI_MEDIA_INVALID && !muted);
    assert(xiaotai_media_get_output(&level, NULL) == XIAOTAI_MEDIA_INVALID && level == 77);
    assert(xiaotai_media_get_output(&level, (bool *)&level) == XIAOTAI_MEDIA_INVALID && level == 77);
    assert(xiaotai_media_get_output(&level, &muted) == XIAOTAI_MEDIA_OK && level == 100 && muted);
    assert(xiaotai_media_set_output(0, false) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_get_output(&level, &muted) == XIAOTAI_MEDIA_OK && !level && !muted);
    assert(xiaotai_media_set_output(60, false) == XIAOTAI_MEDIA_OK);
    assert(!reserve(41, &video_cfg));
    int before_retry = camera_starts;
    atomic_store(&fail_open, 1);
    assert(xiaotai_media_start(41) != XIAOTAI_MEDIA_OK);
    assert(!cameras && !opens);
    assert(camera_starts == before_retry + 1);
    atomic_store(&fail_open, 0);
    assert(!xiaotai_media_start(41));
    assert(camera_starts == before_retry + 2 && cameras == 1);
    assert(xiaotai_media_start(41) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_request_key(0) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_request_key(0x100000029ULL) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_request_key(41) == XIAOTAI_MEDIA_OK);
    expected_generation = 41;
    assert(xiaotai_media_take(0, XIAOTAI_FRAME_AUDIO, consume) == XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_take(41, (xiaotai_frame_kind_t)99, consume) == XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_take(41, XIAOTAI_FRAME_AUDIO, NULL) == XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_take(40, XIAOTAI_FRAME_AUDIO, consume) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_take(0x100000029ULL, XIAOTAI_FRAME_AUDIO, consume) == XIAOTAI_FRAME_INACTIVE);
    assert(!received);
    xiaotai_media_frame_t a = take(false);
    assert(a.size == 160 && a.format == XIAOTAI_FRAME_PCMA);
    const uint8_t dtx[] = {0xf8, 0xff, 0xfe};
    assert(xiaotai_media_submit(
               41, &(xiaotai_media_frame_t){.format = XIAOTAI_FRAME_OPUS_16K, .data = dtx, .size = sizeof dtx}) ==
           XIAOTAI_FRAME_INVALID);
    assert(xiaotai_media_submit(40, &a) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_submit(41, &a) == XIAOTAI_FRAME_OK);
    assert(xiaotai_media_submit(41, NULL) == XIAOTAI_FRAME_INVALID);
    a.key = true;
    assert(xiaotai_media_submit(41, &a) == XIAOTAI_FRAME_INVALID);
    a.key = false;
    a.size = XIAOTAI_PCMA_DOWN_MAX + 1;
    assert(xiaotai_media_submit(41, &a) == XIAOTAI_FRAME_INVALID);
    next_result = XIAOTAI_FRAME_AGAIN;
    xiaotai_media_frame_t v = take(true);
    assert(v.key && v.size == 32 && v.data[0] == 0x59);
    next_result = XIAOTAI_FRAME_OK;
    v = take(true);
    assert(v.key && v.size == 32 && v.data[0] == 0x59);
    assert(xiaotai_media_set_inputs(40, true, XIAOTAI_MEDIA_CAMERA_BLACK) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_set_inputs(41, true, XIAOTAI_MEDIA_CAMERA_BLACK));
    v = take(true);
    assert(v.key && v.size == sizeof(black_720x960) && !memcmp(v.data, black_720x960, v.size));
    a = take(false);
    for (size_t i = 0; i < a.size; i++) assert(a.data[i] == 0xd5);
    /* A successful reopen after privacy may still produce zero frames.
     * Keep the original take deadline: recover locally, without a new call. */
    assert(!cameras);
    int stalled = camera_starts + 1;
    starve_at = stalled;
    assert(!xiaotai_media_set_inputs(41, false, XIAOTAI_MEDIA_CAMERA_LIVE));
    v = take(true);
    assert(v.key && v.data[0] == 0x59);
    assert(camera_starts == stalled + 1 && cameras == 1 && !fault);
    assert(take(false).format == XIAOTAI_FRAME_PCMA);
    puts("stream: recovered a silent camera on privacy exit, next frame is an IDR");
    assert(atomic_load(&writes) > 0);
    assert(!xiaotai_media_set_inputs(41, false, XIAOTAI_MEDIA_CAMERA_OFF) && !cameras);
    assert(xiaotai_media_set_inputs(42, false, XIAOTAI_MEDIA_CAMERA_LIVE) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_take(41, XIAOTAI_FRAME_VIDEO, consume) == XIAOTAI_FRAME_INACTIVE);
    assert(!xiaotai_media_set_inputs(41, false, XIAOTAI_MEDIA_CAMERA_LIVE));
    v = take(true);
    assert(v.key && v.data[0] == 0x59 && cameras == 1);
    /* A published loan blocked by a slow consumer is not a silent source. */
    int before_pause = camera_starts;
    xiaotai_delay_ms(750);
    v = take(true);
    assert(v.key && camera_starts == before_pause && cameras == 1);

    /* Drop the source after a successful frame. Stop sending while the
     * recovery close is blocked. No stale reopen or privacy bypass. */
    starve_at = camera_starts;
    hold_close = 1;
    for (int i = 0; i < 600 && !closing_camera; i++) xiaotai_delay_ms(4);
    assert(closing_camera && cameras == 1);
    pthread_t thread;
    assert(!pthread_create(&thread, NULL, resume_close, NULL));
    assert(!xiaotai_media_set_inputs(41, false, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!pthread_join(thread, NULL));
    assert(!cameras && camera_starts == before_pause && !fault);
    puts("stream: slow consumer keeps camera, revoked send during recovery stays closed");
    assert(xiaotai_media_stop(40, 0) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_set_capture(41, false));
    assert(!xiaotai_media_stop(41, 0));
    assert(!atomic_load(&cameras));
    assert(xiaotai_media_set_output(40, false) == XIAOTAI_MEDIA_OK);
    assert(!xiaotai_media_prepare_audio_profile(42, &receive, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE, opus_pair));
    hold_open = true;
    const uint8_t packet[] = {0xf8, 0xff, 0xfe};
    xiaotai_media_frame_t first = {.format = XIAOTAI_FRAME_OPUS_16K, .data = packet, .size = sizeof(packet)};
    assert(!pthread_create(&thread, NULL, during_start, &first));
    assert(!xiaotai_media_start(42));
    assert(!progress(42, false));
    assert(progress(42, true) && progress(42, false)); /* empty sealed burst */
    assert(!xiaotai_media_flush_playback(42));
    assert(!progress(42, false));
    uint64_t result = UINT64_MAX;
    assert(xiaotai_media_playback_progress(42, true, (bool *)((uint8_t *)&result + 1), &result) ==
           XIAOTAI_MEDIA_INVALID && result == UINT64_MAX);
    assert(!pthread_join(thread, NULL));
    xiaotai_delay_ms(60);
    assert(xiaotai_media_submit(
               42, &(xiaotai_media_frame_t){.format = XIAOTAI_FRAME_PCMA, .data = dtx, .size = sizeof dtx}) ==
           XIAOTAI_FRAME_INVALID);
    expected_generation = 42;
    assert(xiaotai_media_take(42, XIAOTAI_FRAME_AUDIO, consume) == XIAOTAI_FRAME_INACTIVE);
    assert(!xiaotai_media_set_capture(42, true));
    a = take(false);
    assert(a.format == XIAOTAI_FRAME_OPUS_16K && a.size > 0);
    int before_mute = atomic_load(&flushes);
    assert(xiaotai_media_request_key(42) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_set_output(40, true) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_get_output(&level, &muted) == XIAOTAI_MEDIA_OK && level == 40 && muted);
    for (int i = 0; i < 400 && (flushes == before_mute || sink_level); i++) xiaotai_delay_ms(3);
    assert(!sink_level && flushes > before_mute);
    int before = atomic_load(&writes);
    assert(xiaotai_media_submit(41, &a) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_submit(42, &a) == XIAOTAI_FRAME_OK);
    (void)progress(42, true);
    for (int i = 0; i < 500 && atomic_load(&writes) == before; i++) xiaotai_delay_ms(4);
    assert(atomic_load(&writes) > before && atomic_load(&sink_peak) == 0);
    assert(xiaotai_media_set_output(36, false) == XIAOTAI_MEDIA_OK);
    for (int i = 0; i < 400 && sink_level != 36; i++) xiaotai_delay_ms(3);
    assert(sink_level == 36);
    a = take(false);
    before = atomic_load(&writes);
    assert(xiaotai_media_submit(42, &a) == XIAOTAI_FRAME_OK);
    (void)progress(42, true);
    for (int i = 0; i < 500 && atomic_load(&writes) == before; i++) xiaotai_delay_ms(4);
    assert(atomic_load(&writes) > before && atomic_load(&sink_peak) > 0);
    puts("stream: active Opus mute flushes queued playout, writes silence and resumes on next gain");
    /* A 40 ms Opus packet containing two 20 ms DTX frames. The device
     * consumes one period per write, including the first period. */
    const uint8_t two[] = {0xf9, 0xff, 0xfe, 0xff, 0xfe};
    first.data = two;
    first.size = sizeof(two);
    before = writes;
    assert(xiaotai_media_submit(42, &first) == XIAOTAI_FRAME_OK);
    (void)progress(42, true);
    for (int i = 0; i < 500 && writes < before + 2; i++) xiaotai_delay_ms(4);
    assert(writes == before + 2);
    puts("stream: long AI packet reaches the speaker in two periods");
    assert(xiaotai_media_flush_playback(41) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_flush_playback(42));
    /* Flush clears the seal. An empty new turn only drains after end. */
    assert(!progress(42, false));
    (void)progress(42, true);
    for (int i = 0; i < 500 && !progress(42, false); ++i) xiaotai_delay_ms(4);
    assert(progress(42, false));
    assert(xiaotai_media_submit(42, &first) == XIAOTAI_FRAME_OK);
    (void)progress(42, true);
    for (int i = 0; i < 500 && writes < before + 4; i++) xiaotai_delay_ms(4);
    assert(writes == before + 4);
    /* Six 20 ms DTX frames are one legal 120 ms downlink packet. */
    const uint8_t six[] = {0xfb, 6, 0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe};
    first.data = six;
    first.size = sizeof six;
    before = writes;
    assert(xiaotai_media_submit(42, &first) == XIAOTAI_FRAME_OK);
    (void)progress(42, true);
    for (int i = 0; i < 500 && writes < before + 6; i++) xiaotai_delay_ms(4);
    assert(writes == before + 6);
    const uint8_t seven[] = {0xfb, 7,    0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe,
                             0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe, 0xff, 0xfe};
    first.data = seven;
    first.size = sizeof seven;
    assert(xiaotai_media_submit(42, &first) == XIAOTAI_FRAME_INVALID);
    assert(!xiaotai_media_stop(42, 0));
    assert(xiaotai_media_submit(42, &a) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_take(42, XIAOTAI_FRAME_AUDIO, consume) == XIAOTAI_FRAME_INACTIVE);
    assert(atomic_load(&opens) == 2 && atomic_load(&closes) == 2);
    /* A permanently silent source gets one attempt, then the original
     * stream deadline. Do not prolong the session with repeated reopen. */
    int prior = camera_starts;
    starve_forever = 1;
    assert(xiaotai_media_set_output(40, false) == XIAOTAI_MEDIA_OK);
    assert(!reserve(43, &video_cfg));
    int64_t started = xiaotai_time_us();
    assert(!xiaotai_media_start(43));
    for (int i = 0; i < 550 && !fault; i++) xiaotai_delay_ms(10);
    assert(fault == 43 && camera_starts == prior + 2 && !cameras);
    assert(xiaotai_time_us() - started >= 3000000);
    assert(xiaotai_media_stop(43, 0) == XIAOTAI_MEDIA_IO);
    fault = 0;
    puts("stream: persistent starvation times out after one local reopen");
    assert(atomic_load(&opens) == 3 && atomic_load(&closes) == 3);
    realtime_pressure();
    camera_ownership();
    camera_loss();
    sender_pauses();
    tagged_audio();
    fixed_audio();
    /* The last PCM close failed after hardware teardown. Its diagnostic
     * lasts through IDLE, and the next generation must still reach READY. */
    for (unsigned i = 0; i < 2; ++i) {
        assert(xiaotai_media_set_output(40, false) == XIAOTAI_MEDIA_OK);
        assert(!reserve(400 + i, &duplex));
        assert(!xiaotai_media_start(400 + i) && !fault);
        if (!i) atomic_store(&restore_error, -EAGAIN);
        assert(xiaotai_media_stop(400 + i, 0) == (i ? XIAOTAI_MEDIA_OK : XIAOTAI_MEDIA_IO));
    }
    puts("stream: failed OEM restore reported and next generation opened");
    assert(!reserve(690, &(xiaotai_media_config_t){.capture = true}));
#ifdef XT_JOINED_MEDIA
    const xiaotai_media_local_options_t options = {
        .version = XIAOTAI_MEDIA_LOCAL_VERSION, .bytes = sizeof(options),
        .flags = XIAOTAI_MEDIA_LOCAL_CLIPS, .max_samples = XIAOTAI_MEDIA_CLIP_MIN_SAMPLES};
    assert(!xiaotai_media_enable_local(690, &options));
    /* Local audio is active but this assembly has no image consumer. */
    assert(xiaotai_media_set_inputs(690, false, XIAOTAI_MEDIA_CAMERA_OBSERVE) == XIAOTAI_MEDIA_UNSUPPORTED);
#else
    observe = true;
#endif
    assert(xiaotai_media_set_inputs(690, false, XIAOTAI_MEDIA_CAMERA_LIVE) == XIAOTAI_MEDIA_STATE);
    assert(!raw_starts);
    assert(!xiaotai_media_start(690));
#if defined(XT_WAKE_MODEL) && !defined(XT_JOINED_MEDIA)
    assert(raw_starts == 1);
#endif
    assert(xiaotai_media_set_capture(690, true) == XIAOTAI_MEDIA_STATE);
#ifdef XT_JOINED_MEDIA
    xiaotai_media_local_clip_t clip = {0};
    int64_t deadline = xiaotai_time_us() + 15000000;
    for (;;) {
        xiaotai_media_status_t rc = xiaotai_media_take_local_clip(690, &clip);
        if (rc == XIAOTAI_MEDIA_OK) break;
        assert(rc == XIAOTAI_MEDIA_BUSY && xiaotai_time_us() < deadline);
        xiaotai_delay_ms(5);
    }
    /* Continuous speech reserves the final second for the next clip. */
    assert(clip.generation == 690 && clip.pcm && clip.samples == options.max_samples - 16000U && !cameras);
    int16_t first_sample = clip.pcm[0];
#else
    for (unsigned n = 0; n < 500 && !observations; ++n) xiaotai_delay_ms(4);
    assert(observations && !cameras);
#endif
    assert(xiaotai_media_take(690, XIAOTAI_FRAME_AUDIO, consume) == XIAOTAI_FRAME_INACTIVE);
    assert(xiaotai_media_take(690, XIAOTAI_FRAME_VIDEO, consume) == XIAOTAI_FRAME_INACTIVE);
    assert(!xiaotai_media_stop(690, 0));
#ifdef XT_JOINED_MEDIA
    assert(clip.pcm[0] == first_sample && !xt_canvas_open(691, 15, 320, 240));
    assert(!reserve(691, &(xiaotai_media_config_t){.capture = true}));
    assert(xiaotai_media_enable_local(691, &options) == XIAOTAI_MEDIA_BUSY);
    assert(xiaotai_media_return_local_clip(691, &clip) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_return_local_clip(690, &clip));
    assert(!xiaotai_media_enable_local(691, &options));
    assert(!xiaotai_media_start(691));
    assert(!xiaotai_media_stop(691, 0));
    assert(!xt_canvas_close());
    puts("joined: local audio clip retirement, decoder lifecycle and missing image consumer passed");
#endif
    puts("stream: local analysis accepted PCM and refused publication");
    assert(!xiaotai_media_set_output(30, false));
    assert(!reserve(700, &duplex));
    assert(!xiaotai_media_start(700));
    atomic_store(&output_loan, true);
    assert(xiaotai_media_stop(700, 0) == XIAOTAI_MEDIA_IO);
    assert(reserve(701, &duplex) == XIAOTAI_MEDIA_BUSY);
    atomic_store(&output_loan, false);
    assert(!reserve(702, &duplex));
    assert(!xiaotai_media_start(702));
    assert(!xiaotai_media_stop(702, 0));
    puts("stream: shutdown retained a busy channel until its loan returned, then reopened");
    assert(opens == closes);
    prompt_audio();
    camera_black();
    camera_geometry();
    inputs_stop_concurrency();
    puts("stream: startup rollback, PCMA, Opus, key frames, privacy, drain and teardown passed");
    return 0;
}
