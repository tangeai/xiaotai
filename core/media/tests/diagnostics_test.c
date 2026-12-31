// SPDX-License-Identifier: MIT
#include "xiaotai/media_control.h"
#include "xiaotai/media.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "%d: %s\n", __LINE__, #expr); abort(); } } while (0)

/* Generation 8 fills the 20 s burst queue of a board with external RAM. */
bool __wrap_xiaotai_mem_has_external(void) { return true; }

static unsigned reads, writes;
static bool fail_write, hold, timeout_only;
static unsigned gate_open, block;
static xiaotai_signal_t closed_read, speaker_entered, speaker_resume;
static xiaotai_signal_t entered, resume;
/* The microphone advances one scripted 20 ms block per handshake. */
static atomic_bool scripted, writing;
static bool ptt;
static _Thread_local bool release_write;
static bool fixed_input, hold_encoder;
static int16_t amplitude, narrow[160];

void __real_xiaotai_media_alaw_encode(const int16_t *, size_t, uint8_t *);
void __wrap_xiaotai_media_alaw_encode(const int16_t *pcm, size_t count, uint8_t *bytes)
{
    if (fixed_input) {
        assert(count == 160);
        memcpy(narrow, pcm, sizeof narrow);
    }
    __real_xiaotai_media_alaw_encode(pcm, count, bytes);
    if (hold_encoder) {
        hold_encoder = false;
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
    }
}
static _Thread_local int64_t mic_us;
static _Thread_local bool release_read, release_borrow;
static xiaotai_signal_t borrowed, return_slot;
static bool backlog, park_next;
static uint64_t reopening;
static xiaotai_frame_result_t copy(uint64_t g, const xiaotai_media_frame_t *f);

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    if (release_borrow && ms == XIAOTAI_WAIT_FOREVER) {
        release_borrow = false;
        xiaotai_signal_give(&return_slot);
    } else if (release_read && ms == XIAOTAI_WAIT_FOREVER) {
        release_read = false;
        xiaotai_signal_give(&resume);
    } else if (release_write && ms == XIAOTAI_WAIT_FOREVER) {
        release_write = false;
        xiaotai_signal_give(&speaker_resume);
    }
    return __real_xiaotai_signal_take(signal, ms);
}

static void unmute(uint64_t g, xiaotai_media_camera_gate_t camera)
{
    release_read = true;
    assert(!xiaotai_media_set_inputs(g, false, camera));
    if (release_read) {
        release_read = false;
        xiaotai_signal_give(&resume);
    }
    assert(xiaotai_signal_take(&entered, 3000));
}

static xiaotai_err_t close_mic(void *p)
{
    if (ptt) assert(!atomic_load(&writing));
    if (reopening) {
        /* The final muted read completed while the controller waited.
         * No new sink may pin that slot during the unlocked reopen. */
        assert(xiaotai_media_take(reopening, XIAOTAI_FRAME_AUDIO, copy) == XIAOTAI_FRAME_AGAIN);
    }
    backlog = false;
    (void)p;
    return XIAOTAI_OK;
}
int64_t __real_xiaotai_time_us(void);
int64_t __wrap_xiaotai_time_us(void)
{
    return mic_us ? mic_us : __real_xiaotai_time_us();
}

static xiaotai_err_t ok(void *p)
{
    (void)p;
    return XIAOTAI_OK;
}
static xiaotai_err_t volume(void *p, uint8_t v)
{
    (void)v;
    return ok(p);
}
static xiaotai_err_t open_mic(void *p)
{
    if (gate_open) {
        ++gate_open;
        block = 0;
    }
    return ok(p);
}
static xiaotai_err_t record(void *p, void *data, size_t n, size_t *got)
{
    (void)p;
    if (atomic_load(&scripted)) {
        if (gate_open == 2) { /* Room awaiting PTT. */
            xiaotai_delay_ms(1);
            return XIAOTAI_ERR_TIMEOUT;
        }
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
        if (!atomic_load(&scripted)) return XIAOTAI_ERR_TIMEOUT;
        ++reads;
        if (!ptt) mic_us = reads * 20000LL;
        int16_t level = backlog && reads == 6 ? 24000 : amplitude;
        for (size_t i = 0; i < n / 2; ++i) ((int16_t *)data)[i] = fixed_input ? level : (int16_t)(reads * 1024);
        *got = n;
        return XIAOTAI_OK;
    }
    if (gate_open) {
        ++block;
        if (gate_open == 2 && block == 3) xiaotai_signal_give(&closed_read);
        memset(data, gate_open == 2 ? 0x55 : 0, n);
        *got = n;
        xiaotai_delay_ms(1);
        return XIAOTAI_OK;
    }
    if (park_next) {
        park_next = false;
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    ++reads;
    if (reads == 2) return XIAOTAI_ERR_TIMEOUT;
    if (reads == (timeout_only ? 53U : 54U)) {
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    xiaotai_delay_ms(1);
    for (size_t i = 0; i < n / 2; i++)
        ((int16_t *)data)[i] = timeout_only && reads >= 50 && reads <= 52
                                 ? (int16_t)(4096 * (reads - 49)) : INT16_MIN;
    *got = !timeout_only && reads == 3 ? n - 2 : n;
    return XIAOTAI_OK;
}
static void stats(void *p, xiaotai_audio_stats_t *out)
{
    (void)p;
    if (ptt) {
        out->overruns = reads;
        return;
    }
    if (gate_open) {
        /* First open wraps by five. The closed interval advances to 100,
         * then two further blocks are lost after the new settling period. */
        out->overruns = gate_open == 2 ? (block == 1 ? UINT32_MAX - 1 : 3) : (block == 1 ? 100 : 102);
        if (gate_open == 2 && block == 2) {
            xiaotai_signal_give(&entered);
            assert(xiaotai_signal_take(&resume, 3000));
        }
        return;
    }
    out->overruns = reads <= 1 ? UINT32_MAX - 1 : reads < 55 ? 3 : 7;
}
static xiaotai_err_t play(void *p, void *data, size_t n)
{
    (void)p;
    (void)n;
    if (atomic_load(&scripted)) {
        if (++writes == 1) {
            atomic_store(&writing, true);
            xiaotai_signal_give(&speaker_entered);
            assert(xiaotai_signal_take(&speaker_resume, 3000));
            atomic_store(&writing, false);
        }
        return XIAOTAI_OK;
    }
    if (++writes == 1 && hold) {
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    if (writes == 3 && !fail_write) {
        assert(!*(int16_t *)data);
        xiaotai_signal_give(&entered);
    }
    return fail_write ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static const xiaotai_audio_input_t *input(void *p, size_t i)
{
    (void)p;
    static xiaotai_audio_input_t m = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100, .settle_ms = 20},
        .open = open_mic,
        .close = close_mic,
        .read = record,
        .stats = stats};
    m.info.group = ptt ? 1 : 0;
    return i ? NULL : &m;
}
static const xiaotai_audio_output_t *output(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t s = {.desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
                                             .info = {.group = 1, .max_write_frames = 160, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
                                             .open = ok,
                                             .close = ok,
                                             .write = play,
                                             .set_volume = volume};
    return i ? NULL : &s;
}
static const uint8_t jpeg[] = {255, 216, 5, 4, 255, 217};
static xiaotai_err_t camera_open(void *p, const xiaotai_camera_mode_t *mode)
{
    assert(mode->format == XIAOTAI_CAMERA_JPEG);
    return ok(p);
}
static xiaotai_err_t power(void *p, bool on)
{
    (void)on;
    return ok(p);
}
static xiaotai_err_t borrow(void *p, xiaotai_camera_frame_t *raw)
{
    xiaotai_delay_ms(2);
    *raw = (xiaotai_camera_frame_t){.data = jpeg, .size = sizeof jpeg, .format = XIAOTAI_CAMERA_JPEG};
    return ok(p);
}
static xiaotai_err_t release(void *p, xiaotai_camera_frame_t *raw)
{
    assert(raw->data == jpeg);
    return ok(p);
}
static const xiaotai_camera_t *camera(void *p, size_t i)
{
    (void)p;
    static const xiaotai_camera_t c = {.desc = {.formats = XIAOTAI_CAMERA_JPEG, .max_width = 2, .max_height = 2},
                                       .open = camera_open,
                                       .close = ok,
                                       .set_power = power,
                                       .borrow = borrow,
                                       .release = release};
    return i ? NULL : &c;
}
static xiaotai_frame_result_t video(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == 11 && f->key && f->size == sizeof jpeg);
    return XIAOTAI_FRAME_OK;
}
const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_input = input, .audio_output = output, .camera = camera};
    return &board;
}
static uint8_t data[160];
static xiaotai_media_frame_t frame = {XIAOTAI_FRAME_PCMA, data, sizeof data, 0, false};
static xiaotai_frame_result_t copy(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    memcpy(data, f->data, sizeof data);
    return XIAOTAI_FRAME_OK;
}
static xiaotai_media_diagnostics_t snapshot(uint64_t g)
{
    xiaotai_media_diagnostics_t d;
    assert(!xiaotai_media_get_diagnostics(g, &d) && d.generation == g);
    return d;
}
static void *gate_off(void *arg)
{
    (void)arg;
    assert(!xiaotai_media_set_capture(12, false));
    return NULL;
}

static void gate_at_stats(void)
{
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true};
    gate_open = 1;
    assert(!xiaotai_signal_init(&closed_read));
    assert(!xiaotai_media_prepare(12, &cfg) && !xiaotai_media_start(12));
    assert(xiaotai_signal_take(&entered, 3000));
    pthread_t controller;
    assert(!pthread_create(&controller, NULL, gate_off, NULL));
    int64_t end = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t r;
    do {
        assert(xiaotai_time_us() < end);
        r = xiaotai_media_take(12, XIAOTAI_FRAME_AUDIO, copy);
    } while (r == XIAOTAI_FRAME_AGAIN);
    assert(r == XIAOTAI_FRAME_INACTIVE);
    xiaotai_signal_give(&resume);
    assert(!pthread_join(controller, NULL));
    assert(xiaotai_signal_take(&closed_read, 3000));
    xiaotai_media_diagnostics_t d = snapshot(12);
    assert(d.capture_overruns == 5 && !d.input_samples && !d.audio_drops);
    assert(!xiaotai_media_set_capture(12, true));
    end = xiaotai_time_us() + 3000000;
    do {
        assert(xiaotai_time_us() < end);
        r = xiaotai_media_take(12, XIAOTAI_FRAME_AUDIO, copy);
    } while (r == XIAOTAI_FRAME_AGAIN);
    assert(!r);
    for (size_t i = 0; i < sizeof data; i++) assert(data[i] == 0xd5);
    assert(snapshot(12).capture_overruns == 7);
    assert(!xiaotai_media_stop(12, 0));
    xiaotai_signal_deinit(&closed_read);
    const xiaotai_media_config_t silent = {.decode_audio = true};
    assert(!xiaotai_media_prepare(13, &silent) && !xiaotai_media_start(13));
    assert(!snapshot(13).capture_overruns);
    assert(xiaotai_media_get_diagnostics(12, &d) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_stop(13, 0));
}

static void next_block(void)
{
    xiaotai_signal_give(&resume);
    assert(xiaotai_signal_take(&entered, 3000));
}

static xiaotai_frame_result_t pinned_head(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == 15 && f->timestamp_ms == 160 && f->size == sizeof data);
    assert(f->data[100] == xiaotai_media_alaw_encode_sample(8192));
    memcpy(data, f->data, sizeof data);
    next_block(); /* Fourth frame cannot overwrite the borrowed head. */
    assert(f->timestamp_ms == 160 && !memcmp(data, f->data, sizeof data));
    return XIAOTAI_FRAME_OK;
}

static uint32_t captured_ms;
static xiaotai_frame_result_t capture_block(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(f->format == XIAOTAI_FRAME_PCMA && f->size == sizeof data);
    captured_ms = f->timestamp_ms;
    return copy(g, f);
}

static void check_silent_tick(uint64_t g)
{
    assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
    for (unsigned j = 0; j < 160; ++j) assert(data[j] == 0xd5);
    assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block) == XIAOTAI_FRAME_AGAIN);
}

static void check_capture_cadence(uint64_t g, bool preview, bool duplex, bool room)
{
    reads = writes = 0;
    gate_open = room ? 1 : 0;
    atomic_store(&scripted, true);
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = !room, .decode_audio = true,
                                        .playback = duplex,
                                        .video = preview ? XIAOTAI_VIDEO_MJPEG : XIAOTAI_VIDEO_OFF};
    assert(!xiaotai_media_prepare_profile(g, &cfg, duplex ? XIAOTAI_PLAYBACK_CONTINUOUS : XIAOTAI_PLAYBACK_DEFAULT,
                                           XIAOTAI_H264_LIVE));
    assert(!xiaotai_media_start(g));
    if (room) assert(!xiaotai_media_set_capture(g, true));
    assert(xiaotai_signal_take(&entered, 3000));
    next_block(); /* Mic settling. */
    for (unsigned i = 2; i <= 7; ++i) {
        next_block();
        assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
        assert(captured_ms == i * 20U && data[100] == xiaotai_media_alaw_encode_sample(i * 1024));
    }
    assert(!snapshot(g).audio_drops);
    if (duplex && !room) {
        /* Hold one write in the driver, fill the remaining 360 ms of audio
         * and verify playback pressure cannot evict a capture block. */
        const xiaotai_media_frame_t packet = {XIAOTAI_FRAME_PCMA, data, sizeof data, 0, false};
        for (unsigned i = 0; i < 16; ++i) assert(!xiaotai_media_submit(g, &packet));
        assert(xiaotai_signal_take(&speaker_entered, 3000));
        for (unsigned i = 0; i < 3; ++i) assert(!xiaotai_media_submit(g, &packet));
        assert(xiaotai_media_submit(g, &packet) == XIAOTAI_FRAME_AGAIN);
    }
    for (unsigned i = 0; i < 3; ++i) next_block();
    if (preview) {
        assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, pinned_head));
        assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block) && captured_ms == 180);
        assert(snapshot(g).audio_drops == 1);
    } else if (duplex) {
        CHECK(!snapshot(g).audio_drops);
        for (unsigned i = 8; i <= 9; ++i) {
            CHECK(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
            CHECK(captured_ms == 20U * i && data[100] == xiaotai_media_alaw_encode_sample(i * 1024));
        }
    } else {
        /* Default capture still keeps only the newest block. */
        CHECK(snapshot(g).audio_drops == 2);
    }
    CHECK(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block) && captured_ms == 200);
    CHECK(data[100] == xiaotai_media_alaw_encode_sample(10240));
    CHECK(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block) == XIAOTAI_FRAME_AGAIN);
    next_block();
    assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
    assert(captured_ms == (preview ? 240U : 220U));
    if (room) {
        /* Ten eight-frame bursts exercise wrap-around, including 70 packets
         * that a newest-only slot would replace before the pump catches up. */
        for (unsigned burst = 0; burst < 10; ++burst) {
            const uint32_t before = captured_ms;
            for (unsigned i = 0; i < 7; ++i) next_block();
            hold_encoder = true;
            next_block(); /* Seven waiting, one in flight at the release edge. */
            CHECK(!snapshot(g).audio_drops);
            next_block(); /* Commit the in-flight packet while TALK remains open. */
            for (unsigned i = 0; i < 8; ++i) {
                CHECK(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
                CHECK(captured_ms == before + (i + 1) * 20U);
            }
        }
        CHECK(!snapshot(g).audio_drops);
    }
    const uint32_t muted_ms = captured_ms + 20U;
    const xiaotai_media_camera_gate_t camera = preview ? XIAOTAI_MEDIA_CAMERA_LIVE : XIAOTAI_MEDIA_CAMERA_OFF;
    assert(!xiaotai_media_set_inputs(g, true, camera));
    next_block(); /* Preserve only the clock of the read crossing mute. */
    check_silent_tick(g);
    CHECK(captured_ms == muted_ms);
    for (unsigned i = 0; i < 2; ++i) {
        next_block();
        assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
        CHECK(captured_ms == muted_ms + 20U * (i + 1));
        for (size_t j = 0; j < sizeof data; ++j) assert(data[j] == 0xd5);
    }
    if (duplex && !room) {
        xiaotai_signal_give(&speaker_resume);
        const int64_t limit = xiaotai_time_us() + 3000000;
        while (snapshot(g).decoded_samples < 19U * 320U) {
            assert(xiaotai_time_us() < limit);
            xiaotai_delay_ms(1);
        }
        assert(!snapshot(g).playback_write_errors && !snapshot(g).audio_drops);
    }
    atomic_store(&scripted, false);
    xiaotai_signal_give(&resume);
    assert(!xiaotai_media_stop(g, 0));
}

static void privacy_boundary(uint64_t g, int16_t muted_input)
{
    reads = gate_open = 0;
    fixed_input = true;
    amplitude = muted_input;
    atomic_store(&scripted, true);
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true};
    assert(!xiaotai_media_prepare(g, &cfg));
    assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!xiaotai_media_start(g) && xiaotai_signal_take(&entered, 3000));
    next_block(); /* Settling. */
    for (unsigned i = 0; i < 3; ++i) {
        next_block();
        assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
        for (unsigned j = 0; j < 160; ++j) assert(data[j] == 0xd5);
    }
    /* A second device block queued before unmute survives a read fence.
     * Only the device close/drop barrier can retire it. */
    reopening = g;
    backlog = muted_input != 0;
    unmute(g, XIAOTAI_MEDIA_CAMERA_OFF);
    reopening = 0;
    check_silent_tick(g);
    assert(captured_ms == 100U);
    amplitude = 0;
    for (unsigned i = 0; i < 2; ++i) {
        next_block();
        assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
        assert(captured_ms == 120U + i * 20U);
        for (unsigned j = 0; j < 160; ++j) {
            assert(narrow[j] == 0);
            assert(data[j] == 0xd5);
        }
    }
    /* Toggle before the next read completes. Each reopen must discard
     * private input, send silence during settling, then pass fresh PCM. */
    for (unsigned cycle = 0; cycle < 12; ++cycle) {
        assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
        assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
        amplitude = 24000;
        uint32_t last = captured_ms;
        unmute(g, XIAOTAI_MEDIA_CAMERA_OFF);
        check_silent_tick(g);
        assert(captured_ms == last + 20);
        next_block();
        assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
        for (unsigned j = 0; j < 160; ++j) assert(data[j] == 0xd5);
        uint32_t settled = captured_ms;
        assert(settled == last + 40);
        amplitude = 4096;
        next_block();
        assert(!xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block));
        assert(captured_ms == settled + 20);
        assert(data[100] == xiaotai_media_alaw_encode_sample(4096));
    }
    assert(!snapshot(g).audio_drops);
    atomic_store(&scripted, false);
    xiaotai_signal_give(&resume);
    assert(!xiaotai_media_stop(g, 0));
    fixed_input = false;
}

static xiaotai_frame_result_t hold_silent(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == 21 && f->size == sizeof data);
    xiaotai_signal_give(&borrowed);
    assert(xiaotai_signal_take(&return_slot, 3000));
    for (size_t i = 0; i < f->size; ++i) assert(f->data[i] == 0xd5);
    return XIAOTAI_FRAME_OK;
}

static void *borrow_tick(void *arg)
{
    (void)arg;
    assert(!xiaotai_media_take(21, XIAOTAI_FRAME_AUDIO, hold_silent));
    return NULL;
}

static void encoding_boundary(void)
{
    const uint64_t g = 21;
    const xiaotai_media_config_t cfg = {.capture = true, .transmit = true};
    reads = 0;
    fixed_input = true;
    amplitude = 16384;
    atomic_store(&scripted, true);
    assert(!xiaotai_media_prepare(g, &cfg) && !xiaotai_media_start(g));
    assert(xiaotai_signal_take(&entered, 3000));
    next_block(); /* Cold start. */
    unsigned ticks = 0;
    for (unsigned i = 0; i < 2; ++i) {
        hold_encoder = true;
        next_block(); /* Freeze after encoding but before publication. */
        if (!i) {
            assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
            next_block();
        } else {
            unmute(g, XIAOTAI_MEDIA_CAMERA_OFF); /* Join the parked reader. */
        }
        int r = xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, capture_block);
        fprintf(stderr, "encode edge=%u take=%d\n", i, r);
        if (!r) {
            ++ticks;
            assert(captured_ms == 40 + i * 20);
            for (unsigned j = 0; j < sizeof data; ++j) assert(data[j] == 0xd5);
        }
        assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, copy) == XIAOTAI_FRAME_AGAIN);
    }
    assert(ticks == 2 && !snapshot(g).input_samples && !snapshot(g).audio_drops);
    assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
    next_block();
    assert(!xiaotai_signal_init(&borrowed) && !xiaotai_signal_init(&return_slot));
    pthread_t sink;
    assert(!pthread_create(&sink, NULL, borrow_tick, NULL));
    assert(xiaotai_signal_take(&borrowed, 3000));
    release_borrow = true;
    unmute(g, XIAOTAI_MEDIA_CAMERA_OFF);
    assert(!release_borrow && !pthread_join(sink, NULL));
    check_silent_tick(g);
    assert(captured_ms == 100 && !snapshot(g).audio_drops);
    xiaotai_signal_deinit(&borrowed);
    xiaotai_signal_deinit(&return_slot);
    atomic_store(&scripted, false);
    xiaotai_signal_give(&resume);
    assert(!xiaotai_media_stop(g, 0));
    fixed_input = false;
}

static xiaotai_frame_result_t hold_ptt(uint64_t g, const xiaotai_media_frame_t *f)
{
    CHECK(g == 22 && f->size == sizeof data);
    memcpy(data, f->data, sizeof data);
    xiaotai_signal_give(&borrowed);
    CHECK(xiaotai_signal_take(&return_slot, 3000));
    CHECK(!memcmp(data, f->data, sizeof data));
    return XIAOTAI_FRAME_OK;
}

static void *borrow_ptt(void *arg)
{
    (void)arg;
    CHECK(!xiaotai_media_take(22, XIAOTAI_FRAME_AUDIO, hold_ptt));
    return NULL;
}

static void ptt_diagnostics(void)
{
    const uint64_t g = 22;
    const xiaotai_media_config_t cfg = {.capture = true, .decode_audio = true, .playback = true};
    const xiaotai_media_frame_t packet = {XIAOTAI_FRAME_PCMA, data, sizeof data, 0, false};
    CHECK(!xiaotai_signal_init(&speaker_entered) && !xiaotai_signal_init(&speaker_resume));
    CHECK(!xiaotai_signal_init(&borrowed) && !xiaotai_signal_init(&return_slot));
    ptt = true;
    reads = writes = 0;
    atomic_store(&scripted, true);
    CHECK(!xiaotai_media_prepare_profile(g, &cfg, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
    CHECK(!xiaotai_media_start(g) && xiaotai_signal_take(&entered, 3000));
    for (unsigned i = 0; i < 16; ++i) CHECK(!xiaotai_media_submit(g, &packet));
    CHECK(xiaotai_signal_take(&speaker_entered, 3000));
    release_write = release_read = true;
    CHECK(!xiaotai_media_set_capture(g, true));
    CHECK(!release_write && !release_read && xiaotai_signal_take(&entered, 3000));
    next_block();
    CHECK(snapshot(g).input_samples == 320 && snapshot(g).capture_overruns == 1);
    next_block(); /* Leave the first two packets queued. */
    pthread_t sink;
    CHECK(!pthread_create(&sink, NULL, borrow_ptt, NULL));
    CHECK(xiaotai_signal_take(&borrowed, 3000));
    /* A borrowed head must leave room for the rest of a 160 ms burst. */
    for (unsigned i = 2; i < 8; ++i) next_block();
    CHECK(!snapshot(g).audio_drops);
    next_block(); /* Bounded overflow must still protect the borrowed slot. */
    CHECK(snapshot(g).audio_drops == 1);
    release_borrow = true;
    CHECK(!xiaotai_media_set_capture(g, false));
    CHECK(!release_borrow && !pthread_join(sink, NULL));
    next_block(); /* A read straddling release cannot publish or charge overruns. */
    CHECK(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, copy) == XIAOTAI_FRAME_INACTIVE);
    xiaotai_media_diagnostics_t d = snapshot(g);
    CHECK(d.audio_drops == 1 && d.capture_overruns == 9 && d.input_samples == 9 * 320);
    atomic_store(&scripted, false);
    xiaotai_signal_give(&resume);
    CHECK(!xiaotai_media_stop(g, 0));
    xiaotai_signal_deinit(&borrowed);
    xiaotai_signal_deinit(&return_slot);
    xiaotai_signal_deinit(&speaker_entered);
    xiaotai_signal_deinit(&speaker_resume);
}

int main(void)
{
    assert(!xiaotai_hal_init());
    assert(!xiaotai_signal_init(&entered) && !xiaotai_signal_init(&resume));
    xiaotai_media_config_t cfg = {.decode_audio = true};
    xiaotai_media_diagnostics_t d = {.generation = 99};
    assert(xiaotai_media_get_diagnostics(0, &d) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_get_diagnostics(1, NULL) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_get_diagnostics(1, &d) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_prepare_profile(1, &cfg, 1, 0) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prepare_profile(2, &cfg, 0, 1) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prepare_profile(3, &cfg, -1, 0) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prepare_profile(4, &cfg, 0, 2) == XIAOTAI_MEDIA_INVALID);
    assert(!xiaotai_media_prepare(5, &cfg));
    assert(xiaotai_media_enable_loopback(5, true, false) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_enable_loopback(5, false, true) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_finalize_loopback(5) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_start(5));
    assert(xiaotai_media_finalize_loopback(5) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_submit(5, &frame));
    while (!snapshot(5).decoded_samples)
        xiaotai_delay_ms(1);
    assert(snapshot(5).decoded_samples == 320 && snapshot(5).decoded_rms == 5504);
    assert(!xiaotai_media_stop(5, 0));
    cfg.capture = cfg.transmit = true;
    assert(!xiaotai_media_prepare(6, &cfg));
    assert(xiaotai_media_get_diagnostics(6, &d) == XIAOTAI_MEDIA_STATE && d.generation == 99);
    assert(xiaotai_media_enable_loopback(0, true, false) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_enable_loopback(6, false, false) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_enable_loopback(5, true, false) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_enable_loopback(6, true, false));
    assert(!xiaotai_media_enable_loopback(6, true, false));
    assert(xiaotai_media_enable_loopback(6, true, true) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_start(6));
    assert(xiaotai_media_enable_loopback(6, true, false) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_signal_take(&entered, 3000));
    d = snapshot(6);
    assert(d.audio_read_errors == 2 && d.capture_overruns == 5);
    assert(d.input_samples == 50 * 320 && d.input_rms == 32768 && d.audio_drops == 49);
    assert(!xiaotai_media_take(6, XIAOTAI_FRAME_AUDIO, copy));
    assert(xiaotai_media_take(6, XIAOTAI_FRAME_AUDIO, copy) == XIAOTAI_FRAME_AGAIN);
    assert(!xiaotai_media_submit(6, &frame));
    assert(xiaotai_media_finalize_loopback(0) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_finalize_loopback(7) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_finalize_loopback(6));
    assert(snapshot(6).audio_loopback == XIAOTAI_LOOPBACK_PASS);
    assert(!xiaotai_media_submit(6, &frame));
    assert(!xiaotai_media_finalize_loopback(6));
    assert(snapshot(6).audio_loopback == XIAOTAI_LOOPBACK_FAIL);
    assert(!xiaotai_media_set_capture(6, false));
    xiaotai_signal_give(&resume);
    assert(!xiaotai_media_set_capture(6, true));
    while (snapshot(6).input_samples == d.input_samples)
        xiaotai_delay_ms(1);
    assert(snapshot(6).audio_read_errors == 2 && snapshot(6).capture_overruns == 5);
    assert(xiaotai_media_stop(6, 0) == XIAOTAI_MEDIA_IO);
    cfg.capture = cfg.transmit = false;
    cfg.playback = true;
    hold = true;
    assert(!xiaotai_media_prepare_profile(7, &cfg, XIAOTAI_PLAYBACK_CONTINUOUS, 0));
    assert(!xiaotai_media_start(7));
    assert(xiaotai_media_get_diagnostics(6, &d) == XIAOTAI_MEDIA_STATE && d.generation == 6);
    d = snapshot(7);
    assert(!d.audio_read_errors && !d.capture_overruns && !d.input_samples && !d.audio_loopback && !d.audio_drops);
    assert(!xiaotai_media_submit(7, &frame));
    assert(!xiaotai_signal_take(&entered, 100));
    assert(xiaotai_signal_take(&entered, 1000));
    xiaotai_signal_give(&resume);
    assert(xiaotai_signal_take(&entered, 1000));
    assert(!xiaotai_media_stop(7, 0) && writes >= 3);
    writes = 0;
    fail_write = true;
    assert(!xiaotai_media_prepare_profile(8, &cfg, XIAOTAI_PLAYBACK_BURST, 0));
    assert(!xiaotai_media_start(8));
    assert(!xiaotai_media_submit(8, &frame));
    assert(xiaotai_signal_take(&entered, 250));
    for (unsigned i = 0; i < 1000; i++)
        assert(!xiaotai_media_submit(8, &frame));
    assert(xiaotai_media_submit(8, &frame) == XIAOTAI_FRAME_AGAIN);
    xiaotai_signal_give(&resume);
    while (snapshot(8).playback_write_errors < 2)
        xiaotai_delay_ms(1);
    assert(snapshot(8).audio_drops >= 2);
    assert(xiaotai_media_stop(8, 0) == XIAOTAI_MEDIA_IO);
    /* Prime by duration before the wall-clock deadline. */
    writes = 0;
    assert(!xiaotai_media_prepare_profile(9, &cfg, XIAOTAI_PLAYBACK_CONTINUOUS, 0));
    assert(!xiaotai_media_start(9));
    for (unsigned i = 0; i < 16; i++)
        assert(!xiaotai_media_submit(9, &frame));
    assert(xiaotai_signal_take(&entered, 250));
    xiaotai_signal_give(&resume);
    assert(xiaotai_media_stop(9, 1000) == XIAOTAI_MEDIA_IO);

    /* Full playback queue rejects an extra return without spoiling PASS. */
    writes = 0;
    cfg.capture = cfg.transmit = true;
    assert(!xiaotai_media_prepare(10, &cfg));
    assert(!xiaotai_media_enable_loopback(10, true, false));
    assert(!xiaotai_media_start(10));
    for (unsigned i = 0; i < 9; i++) {
        xiaotai_frame_result_t r;
        do {
            xiaotai_delay_ms(1);
            r = xiaotai_media_take(10, XIAOTAI_FRAME_AUDIO, copy);
        } while (r == XIAOTAI_FRAME_AGAIN);
        assert(!r && !xiaotai_media_submit(10, &frame));
        if (!i) assert(xiaotai_signal_take(&entered, 1000));
    }
    assert(!xiaotai_media_set_capture(10, false));
    assert(!xiaotai_media_finalize_loopback(10));
    assert(xiaotai_media_submit(10, &frame) == XIAOTAI_FRAME_AGAIN);
    assert(snapshot(10).audio_loopback == XIAOTAI_LOOPBACK_PASS);
    xiaotai_signal_give(&resume);
    while (snapshot(10).playback_write_errors < 9)
        xiaotai_delay_ms(1);
    assert(!xiaotai_media_set_capture(10, true));
    assert(snapshot(10).playback_write_errors == 9);
    assert(xiaotai_media_stop(10, 0) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_get_diagnostics(10, &d) == XIAOTAI_MEDIA_STATE);
    /* A timeout is still observable after fifty replacement blocks. The
     * video channel succeeds independently of an unmatched audio tail. */
    reads = 0;
    timeout_only = true;
    cfg.playback = false;
    cfg.video = XIAOTAI_VIDEO_MJPEG;
    assert(!xiaotai_media_prepare(11, &cfg));
    assert(!xiaotai_media_enable_loopback(11, true, true));
    assert(!xiaotai_media_start(11));
    assert(xiaotai_signal_take(&entered, 3000));
    /* The pump missed a burst. Keep the newest three 20 ms blocks in order,
     * and purge the remaining block when privacy mode changes. */
    assert(snapshot(11).audio_drops == 47);
    assert(!xiaotai_media_take(11, XIAOTAI_FRAME_AUDIO, copy));
    assert(data[100] == xiaotai_media_alaw_encode_sample(4096));
    assert(!xiaotai_media_take(11, XIAOTAI_FRAME_AUDIO, copy));
    assert(data[100] == xiaotai_media_alaw_encode_sample(8192));
    assert(!xiaotai_media_set_inputs(11, true, XIAOTAI_MEDIA_CAMERA_LIVE));
    park_next = true;
    unmute(11, XIAOTAI_MEDIA_CAMERA_LIVE);
    check_silent_tick(11);
    assert(!xiaotai_media_take(11, XIAOTAI_FRAME_VIDEO, video));
    xiaotai_media_frame_t image = {XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 0, true};
    assert(!xiaotai_media_submit(11, &image));
    assert(!xiaotai_media_finalize_loopback(11));
    d = snapshot(11);
    assert(d.input_samples == 50 * 320 && d.audio_read_errors == 1 && !d.playback_write_errors);
    assert(d.raw_wait_us > 0 && d.raw_checked && !d.raw_invalid && !d.encode_us);
    assert(d.video_loopback == XIAOTAI_LOOPBACK_PASS && d.audio_loopback == XIAOTAI_LOOPBACK_FAIL);
    assert(!xiaotai_media_submit(11, &frame));
    assert(!xiaotai_media_submit(11, &image));
    assert(!xiaotai_media_finalize_loopback(11));
    d = snapshot(11);
    assert(d.video_loopback == XIAOTAI_LOOPBACK_FAIL && d.audio_loopback == XIAOTAI_LOOPBACK_FAIL);
    xiaotai_signal_give(&resume);
    assert(!xiaotai_media_stop(11, 0));
    gate_at_stats();
    check_capture_cadence(14, false, false, false);
    check_capture_cadence(15, true, false, false);
    fail_write = hold = false;
    assert(!xiaotai_signal_init(&speaker_entered) && !xiaotai_signal_init(&speaker_resume));
    check_capture_cadence(16, false, true, false);
    xiaotai_signal_deinit(&speaker_entered);
    xiaotai_signal_deinit(&speaker_resume);
    check_capture_cadence(17, false, true, true);
    privacy_boundary(18, 0);
    privacy_boundary(19, 24000);
    privacy_boundary(20, -24000);
    encoding_boundary();
    ptt_diagnostics();
    xiaotai_signal_deinit(&entered);
    xiaotai_signal_deinit(&resume);
}
