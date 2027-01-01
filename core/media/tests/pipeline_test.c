// SPDX-License-Identifier: MIT
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/port/os.h"
#include "../../../tests/host/support/host_check.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static xiaotai_media_config_t cfg = {.capture = true, .transmit = true, .decode_audio = true, .playback = true};
static uint8_t bytes[160];
static xiaotai_media_frame_t packet = {.format = XIAOTAI_FRAME_PCMA, .data = bytes, .size = sizeof bytes};
static unsigned opens, closes, writes, volume;
static bool fail, hold, fail_close;
static xiaotai_signal_t entered, resume;

#ifdef TEST_WORKER_WAKE
static bool probe_audio, probe_video, probe_capture;
static _Thread_local bool after_device;
bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *sig, uint32_t ms)
{
    if (!after_device || !ms || ms == XIAOTAI_WAIT_FOREVER)
        return __real_xiaotai_signal_take(sig, ms);
    after_device = false;
    /* Stretch the pacing interval so only an explicit wake can pass. */
    xiaotai_signal_give(&entered);
    assert(__real_xiaotai_signal_take(sig, 3000));
    return true;
}
#endif

static unsigned mic_attempts, speaker_attempts;
static bool mic_dead, speaker_dead, queued, reset_failed;
static unsigned next_block;
static bool flushed, speaker_live, unpaced;
static int mic_tag;
static unsigned cam_powered, cam_opens, cam_closes;
static unsigned start_seq, cam_open_seq, mic_open_seq;
static atomic_bool hold_cam_close, hold_mic_open;
static atomic_int active_mic_opens, max_concurrent_mic_opens;
static xiaotai_signal_t cam_closing, cam_close_resume, mic_opening, mic_open_resume;

static xiaotai_err_t open_part(void *p)
{
    if (p == &mic_tag) {
        int cur = atomic_fetch_add(&active_mic_opens, 1) + 1;
        int prev_max = atomic_load(&max_concurrent_mic_opens);
        while (cur > prev_max && !atomic_compare_exchange_weak(&max_concurrent_mic_opens, &prev_max, cur)) {}
        if (atomic_load(&hold_mic_open)) {
            xiaotai_signal_give(&mic_opening);
            assert(xiaotai_signal_take(&mic_open_resume, 3000));
        }
        atomic_fetch_sub(&active_mic_opens, 1);
        ++mic_attempts;
        if (!mic_open_seq) mic_open_seq = ++start_seq;
        if (mic_dead) return XIAOTAI_ERR_INVALID_STATE;
    } else {
        ++speaker_attempts;
        if (speaker_dead) return XIAOTAI_ERR_INVALID_STATE;
        speaker_live = true;
    }
    ++opens;
    return XIAOTAI_OK;
}
static xiaotai_err_t close_part(void *p)
{
    if (p != &mic_tag) speaker_live = false;
    if (p == &mic_tag && queued) {
        if (reset_failed) return XIAOTAI_FAIL;
        flushed = true;
        next_block = 2; /* close drops all unread input, including B */
    }
    ++closes;
    return fail_close ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static xiaotai_err_t record(void *p, void *data, size_t n, size_t *size)
{
    (void)p;
#ifdef TEST_WORKER_WAKE
    if (probe_capture) {
        after_device = true;
        return XIAOTAI_ERR_TIMEOUT;
    }
#endif
    if (queued) {
        if (next_block >= 3 || (next_block == 2 && !flushed)) return XIAOTAI_ERR_TIMEOUT;
        unsigned block = next_block++;
        if (!block) {
            xiaotai_signal_give(&entered);
            /* A completes on the old controller's return or at the device
             * read deadline if a controller waits for the reader to park. */
            (void)xiaotai_signal_take(&resume, 100);
        }
        memset(data, block == 0 ? 0x11 : block == 1 ? 0x22 : 0, n);
    } else memset(data, 0, n);
    *size = n;
    return XIAOTAI_OK;
}
static xiaotai_err_t level(void *p, uint8_t v)
{
    (void)p;
    volume = v;
    return fail ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static xiaotai_err_t play(void *p, void *data, size_t n)
{
    (void)p;
    assert(n && n <= 160 * sizeof(int16_t));
#ifdef TEST_WORKER_WAKE
    after_device = probe_audio;
#endif
    if (writes++ == 0 && hold) {
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    if (volume) {
        assert(((int16_t *)data)[0] > 0);
    } else {
        for (size_t i = 0; i < n / 2; ++i) assert(!((int16_t *)data)[i]);
    }
    return XIAOTAI_OK;
}
static const xiaotai_audio_input_t *input(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_input_t mic = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100, .group = 1},
        .self = &mic_tag,
        .open = open_part,
        .close = close_part,
        .read = record};
    return i ? NULL : &mic;
}
static const xiaotai_audio_output_t *output(void *p, size_t i)
{
    (void)p;
    static xiaotai_audio_output_t speaker = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 160, .group = 1},
        .open = open_part,
        .close = close_part,
        .write = play,
        .set_volume = level};
    speaker.info.flags = unpaced ? 0 : XIAOTAI_AUDIO_OUTPUT_PACED;
    return i ? NULL : &speaker;
}
static xiaotai_err_t cam_power(void *p, bool on)
{
    (void)p;
    if (on) {
        assert(!cam_powered);
        ++cam_powered;
    } else {
        assert(cam_powered && cam_opens == cam_closes);
        --cam_powered;
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_open(void *p, const xiaotai_camera_mode_t *m)
{
    (void)p;
    (void)m;
    assert(cam_powered);
    ++cam_opens;
    if (!cam_open_seq) cam_open_seq = ++start_seq;
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_close(void *p)
{
    (void)p;
    if (atomic_load(&hold_cam_close)) {
        xiaotai_signal_give(&cam_closing);
        assert(xiaotai_signal_take(&cam_close_resume, 3000));
    }
    ++cam_closes;
    return XIAOTAI_OK;
}
static xiaotai_err_t cam_borrow(void *p, xiaotai_camera_frame_t *frame)
{
    (void)p;
    (void)frame;
#ifdef TEST_WORKER_WAKE
    after_device = probe_video;
#endif
    return XIAOTAI_ERR_TIMEOUT;
}
static xiaotai_err_t cam_release(void *p, xiaotai_camera_frame_t *frame)
{
    (void)p;
    (void)frame;
    return XIAOTAI_OK;
}
static const xiaotai_camera_t *camera_dev(void *p, size_t i)
{
    (void)p;
    static const xiaotai_camera_t cam = {
        .desc = {.formats = XIAOTAI_CAMERA_JPEG, .max_width = 160, .max_height = 120, .max_fps = 15},
        .set_power = cam_power,
        .open = cam_open,
        .close = cam_close,
        .borrow = cam_borrow,
        .release = cam_release,
    };
    return i ? NULL : &cam;
}
const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_input = input, .audio_output = output, .camera = camera_dev};
    return &board;
}
static xiaotai_frame_result_t reject(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(f->size == 160 && f->data[0] == 0xd5 && !f->key);
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_BUSY);
    assert(xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, reject) == XIAOTAI_FRAME_AGAIN);
    assert(xiaotai_media_submit(g, &packet) == XIAOTAI_FRAME_AGAIN);
    return XIAOTAI_FRAME_FAILED;
}
static xiaotai_signal_t gate_done;
static xiaotai_frame_result_t blocked(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == 3 && f->data[0] == 0xd5);
    xiaotai_signal_give(&entered);
    assert(xiaotai_signal_take(&resume, 3000));
    assert(f->data[0] == 0xd5);
    return XIAOTAI_FRAME_OK;
}

static void *reader(void *arg)
{
    (void)arg;
    int64_t until = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t r;
    do {
        assert(xiaotai_time_us() < until);
        r = xiaotai_media_take(3, XIAOTAI_FRAME_AUDIO, blocked);
    } while (r == XIAOTAI_FRAME_AGAIN);
    assert(!r);
    return NULL;
}
static void *gate(void *arg)
{
    (void)arg;
    assert(!xiaotai_media_set_capture(3, false));
    xiaotai_signal_give(&gate_done);
    return NULL;
}
static void gate_interleave(void)
{
    pthread_t poller, controller;
    assert(!xiaotai_signal_init(&gate_done));
    assert(!pthread_create(&poller, NULL, reader, NULL));
    assert(xiaotai_signal_take(&entered, 3000));
    assert(!xiaotai_media_finalize_loopback(3));
    xiaotai_media_diagnostics_t diag;
    assert(!xiaotai_media_get_diagnostics(3, &diag) && diag.audio_loopback == XIAOTAI_LOOPBACK_FAIL);
    assert(!pthread_create(&controller, NULL, gate, NULL));
    int64_t until = xiaotai_time_us() + 3000000;
    while (xiaotai_media_take(3, XIAOTAI_FRAME_AUDIO, reject) != XIAOTAI_FRAME_INACTIVE)
        assert(xiaotai_time_us() < until);
    assert(!xiaotai_signal_take(&gate_done, 0));
    xiaotai_signal_give(&resume);
    assert(xiaotai_signal_take(&gate_done, 3000));
    assert(!pthread_join(poller, NULL) && !pthread_join(controller, NULL));
    xiaotai_signal_deinit(&gate_done);
}
typedef struct {
    uint64_t g;
    uint32_t ms;
    xiaotai_media_status_t result;
} drain_t;
static void *drain(void *arg)
{
    drain_t *d = arg;
    assert(xiaotai_media_stop(d->g, d->ms) == d->result);
    return NULL;
}
static void drain_interleave(drain_t d)
{
    writes = 0;
    memset(bytes, 0x80, sizeof bytes);
    fail_close = d.result == XIAOTAI_MEDIA_IO;
    assert(!xiaotai_media_prepare(d.g, &cfg) && !xiaotai_media_start(d.g));
    assert(!xiaotai_media_submit(d.g, &packet));
    assert(xiaotai_signal_take(&entered, 3000));
    assert(!xiaotai_media_submit(d.g, &packet));
    pthread_t controller;
    assert(!pthread_create(&controller, NULL, drain, &d));
    int64_t until = xiaotai_time_us() + 3000000;
    while (xiaotai_media_submit(d.g, &packet) != XIAOTAI_FRAME_INACTIVE) assert(xiaotai_time_us() < until);
    /* Seeing the fence with no sink in flight proves the drain clock has
     * started. Keep the first write blocked through its entire budget. */
    int64_t deadline = xiaotai_time_us() + 1000 * d.ms;
    while (xiaotai_time_us() < deadline) assert(writes == 1);
    xiaotai_signal_give(&resume);
    assert(!pthread_join(controller, NULL));
    assert(writes == 1 && opens == closes);
    fail_close = false;
}
static xiaotai_frame_result_t fresh(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == 9 && f->size == 160);
    fprintf(stderr, "first PCMA after reopening: %02x (fresh C is d5)\n", f->data[159]);
    for (size_t i = 0; i < f->size; ++i) assert(f->data[i] == 0xd5);
    return XIAOTAI_FRAME_OK;
}

static void privacy(void)
{
    xiaotai_media_config_t capture = {.capture = true, .decode_audio = true, .playback = true};
    queued = true;
    assert(!xiaotai_media_prepare_profile(9, &capture, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
    assert(!xiaotai_media_start(9));
    const unsigned outputs = speaker_attempts, inputs = mic_attempts;
    assert(xiaotai_signal_take(&entered, 3000));
    assert(!xiaotai_media_set_capture(9, true));
    assert(speaker_live && speaker_attempts == outputs && mic_attempts == inputs + 1 && flushed);
    xiaotai_signal_give(&resume);
    int64_t limit = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t r;
    do {
        r = xiaotai_media_take(9, XIAOTAI_FRAME_AUDIO, fresh);
        assert(xiaotai_time_us() < limit);
    } while (r == XIAOTAI_FRAME_AGAIN);
    assert(!r);
    for (unsigned i = 0; i < 4; ++i) {
        assert(!xiaotai_media_set_capture(9, false));
        assert(xiaotai_media_take(9, XIAOTAI_FRAME_AUDIO, fresh) == XIAOTAI_FRAME_INACTIVE);
        assert(!xiaotai_media_set_capture(9, true));
        assert(speaker_live && speaker_attempts == outputs && mic_attempts == inputs + 2 + i);
    }
    assert(!xiaotai_media_set_capture(9, false));
    reset_failed = true;
    assert(xiaotai_media_set_capture(9, true) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_take(9, XIAOTAI_FRAME_AUDIO, fresh) == XIAOTAI_FRAME_INACTIVE);
    assert(speaker_live && speaker_attempts == outputs);
    reset_failed = false;
    assert(!xiaotai_media_stop(9, 0));
    queued = false;
}

static void call_gates(void)
{
    /* Continuous audio that started duplex must not become PTT on mute.
     * A listen-first video session must also retain the full group cycle. */
    xiaotai_media_config_t call = cfg;
    for (uint64_t g = 11; g <= 12; ++g) {
        assert(!xiaotai_media_prepare_profile(g, &call, XIAOTAI_PLAYBACK_CONTINUOUS, XIAOTAI_H264_LIVE));
        assert(!xiaotai_media_start(g));
        const unsigned outputs = speaker_attempts, inputs = mic_attempts;
        if (call.transmit) {
            assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));
            assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF));
            assert(speaker_attempts == outputs && mic_attempts == inputs + 1);
            assert(!xiaotai_media_set_capture(g, false));
        }
        assert(!xiaotai_media_set_capture(g, true));
        assert(speaker_attempts == outputs + 1 && speaker_live);
        assert(!xiaotai_media_stop(g, 0) && opens == closes);
        call.transmit = false;
        call.video = XIAOTAI_VIDEO_MJPEG;
    }
}

static void terminal(void)
{
    speaker_dead = true;
    unsigned attempts = speaker_attempts;
    assert(!xiaotai_media_prepare(21, &cfg));
    assert(xiaotai_media_start(21) == XIAOTAI_MEDIA_IO && opens == closes);
    assert(xiaotai_media_start(21) == XIAOTAI_MEDIA_IO && opens == closes);
    assert(speaker_attempts == attempts + 1);
    assert(!xiaotai_media_stop(21, 0));
    assert(xiaotai_media_prepare(22, &cfg) == XIAOTAI_MEDIA_IO);
    assert(speaker_attempts == attempts + 1);
    xiaotai_media_config_t capture = {.capture = true};
    assert(!xiaotai_media_prepare(23, &capture) && !xiaotai_media_start(23));
    assert(!xiaotai_media_stop(23, 0));
    attempts = mic_attempts;
    mic_dead = true;
    assert(!xiaotai_media_prepare(24, &capture));
    assert(xiaotai_media_start(24) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_start(24) == XIAOTAI_MEDIA_IO);
    assert(!xiaotai_media_stop(24, 0));
    assert(xiaotai_media_prepare(25, &capture) == XIAOTAI_MEDIA_IO);
    assert(mic_attempts == attempts + 1 && opens == closes);
}

static void camera_audio_start_rollback(void)
{
    const xiaotai_media_config_t av = {
        .capture = true, .transmit = true, .decode_audio = true, .playback = true, .video = XIAOTAI_VIDEO_MJPEG};
    cam_powered = cam_opens = cam_closes = 0;
    start_seq = cam_open_seq = mic_open_seq = 0;
    const unsigned audio_opens_before = opens;

    assert(xiaotai_media_prepare(10, &av) == XIAOTAI_MEDIA_OK);
    /* Camera opens first; when audio start subsequently fails, camera must be
     * cleanly closed and powered off, leaving the session PREPARED for retry. */
    fail = true;
    assert(xiaotai_media_start(10) == XIAOTAI_MEDIA_IO);
    assert(cam_open_seq > 0 && mic_open_seq > cam_open_seq);
    assert(cam_opens == 1 && cam_closes == 1 && cam_powered == 0);
    assert(opens == closes && opens > audio_opens_before);

    /* Clearing the audio fault allows retrying start cleanly on the same gen. */
    fail = false;
    assert(xiaotai_media_start(10) == XIAOTAI_MEDIA_OK);
    assert(cam_opens == 2 && cam_powered == 1);
    assert(xiaotai_media_stop(10, 0) == XIAOTAI_MEDIA_OK);
    assert(cam_opens == 2 && cam_closes == 2 && cam_powered == 0 && opens == closes);
}

typedef struct {
    uint64_t g;
    bool silence;
    xiaotai_media_camera_gate_t target;
    xiaotai_media_status_t status;
    xiaotai_signal_t *done;
} ctrl_inputs_req_t;

static void *ctrl_set_inputs_thread(void *arg)
{
    ctrl_inputs_req_t *r = arg;
    r->status = xiaotai_media_set_inputs(r->g, r->silence, r->target);
    xiaotai_signal_give(r->done);
    return NULL;
}

typedef struct {
    uint64_t g;
    bool transmit;
    xiaotai_media_status_t status;
    xiaotai_signal_t *done;
} ctrl_capture_req_t;

static void *ctrl_set_capture_thread(void *arg)
{
    ctrl_capture_req_t *r = arg;
    r->status = xiaotai_media_set_capture(r->g, r->transmit);
    xiaotai_signal_give(r->done);
    return NULL;
}

typedef struct {
    uint64_t g;
    xiaotai_media_status_t status;
    xiaotai_signal_t *done;
    atomic_bool *finished;
} ctrl_simple_req_t;

static void *ctrl_flush_thread(void *arg)
{
    ctrl_simple_req_t *r = arg;
    r->status = xiaotai_media_flush_playback(r->g);
    if (r->finished) atomic_store(r->finished, true);
    xiaotai_signal_give(r->done);
    return NULL;
}

static void *ctrl_stop_thread(void *arg)
{
    ctrl_simple_req_t *r = arg;
    r->status = xiaotai_media_stop(r->g, 0);
    if (r->finished) atomic_store(r->finished, true);
    xiaotai_signal_give(r->done);
    return NULL;
}

static uint64_t held_audio_gen;
static xiaotai_frame_result_t hold_audio_sink_cb(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == held_audio_gen && f && f->size == 160);
    xiaotai_signal_give(&entered);
    assert(xiaotai_signal_take(&resume, 3000));
    return XIAOTAI_FRAME_OK;
}

static void *poll_hold_audio_thread(void *arg)
{
    uint64_t g = *(uint64_t *)arg;
    int64_t until = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t r;
    do {
        assert(xiaotai_time_us() < until);
        r = xiaotai_media_take(g, XIAOTAI_FRAME_AUDIO, hold_audio_sink_cb);
        if (r == XIAOTAI_FRAME_AGAIN) xiaotai_delay_ms(1);
    } while (r == XIAOTAI_FRAME_AGAIN);
    assert(r == XIAOTAI_FRAME_OK);
    return NULL;
}

/* Defect 1a: flush_playback() and set_inputs() must not share MEDIA_CONTROL.
 * While set_inputs(CAMERA_OFF) waits for camera_worker, flush_playback() must
 * complete as soon as playback acknowledges flush, without losing wakeups. */
static void test_control_flush_set_inputs_deadlock(uint64_t g)
{
    const xiaotai_media_config_t av = {
        .capture = true, .transmit = true, .decode_audio = true, .playback = true, .video = XIAOTAI_VIDEO_MJPEG};
    xiaotai_signal_t inputs_done, flush_done, stop_done;
    assert(!xiaotai_signal_init(&inputs_done) && !xiaotai_signal_init(&flush_done) && !xiaotai_signal_init(&stop_done));

    /* Round 1: set_inputs waits first, flush_playback finishes while camera close is still held. */
    writes = 0;
    memset(bytes, 0x80, sizeof bytes);
    hold = true;
    atomic_store(&hold_cam_close, true);
    assert(!xiaotai_media_set_output(60, false));
    assert(!xiaotai_media_prepare(g, &av) && !xiaotai_media_start(g));
    assert(!xiaotai_media_submit(g, &packet));
    assert(xiaotai_signal_take(&entered, 3000));

    ctrl_inputs_req_t ireq = {
        .g = g, .silence = false, .target = XIAOTAI_MEDIA_CAMERA_OFF, .done = &inputs_done};
    ctrl_simple_req_t freq = {.g = g, .done = &flush_done};
    pthread_t t_inputs, t_flush;
    assert(!pthread_create(&t_inputs, NULL, ctrl_set_inputs_thread, &ireq));
    assert(xiaotai_signal_take(&cam_closing, 3000));
    xiaotai_delay_ms(10);

    assert(!pthread_create(&t_flush, NULL, ctrl_flush_thread, &freq));
    xiaotai_delay_ms(10);
    /* Release playback write FIRST while cam_close is still held: flush must not deadlock. */
    xiaotai_signal_give(&resume);
    assert(xiaotai_signal_take(&flush_done, 1500));
    assert(freq.status == XIAOTAI_MEDIA_OK);

    atomic_store(&hold_cam_close, false);
    xiaotai_signal_give(&cam_close_resume);
    assert(xiaotai_signal_take(&inputs_done, 1500));
    assert(ireq.status == XIAOTAI_MEDIA_OK);
    assert(!pthread_join(t_flush, NULL) && !pthread_join(t_inputs, NULL));
    hold = false;
    assert(!xiaotai_media_stop(g, 0) && opens == closes && cam_opens == cam_closes);

    /* Round 2: flush_playback waits first, set_inputs(OFF) finishes while playback write is held. */
    const uint64_t g2 = g + 1;
    writes = 0;
    hold = true;
    atomic_store(&hold_cam_close, true);
    assert(!xiaotai_media_prepare(g2, &av) && !xiaotai_media_start(g2));
    assert(!xiaotai_media_submit(g2, &packet));
    assert(xiaotai_signal_take(&entered, 3000));

    freq = (ctrl_simple_req_t){.g = g2, .done = &flush_done};
    ireq = (ctrl_inputs_req_t){
        .g = g2, .silence = false, .target = XIAOTAI_MEDIA_CAMERA_OFF, .done = &inputs_done};
    assert(!pthread_create(&t_flush, NULL, ctrl_flush_thread, &freq));
    xiaotai_delay_ms(10);
    assert(!pthread_create(&t_inputs, NULL, ctrl_set_inputs_thread, &ireq));
    assert(xiaotai_signal_take(&cam_closing, 3000));
    xiaotai_delay_ms(10);
    /* Release camera close FIRST while play() is still held: set_inputs must not deadlock. */
    atomic_store(&hold_cam_close, false);
    xiaotai_signal_give(&cam_close_resume);
    assert(xiaotai_signal_take(&inputs_done, 1500));
    assert(ireq.status == XIAOTAI_MEDIA_OK);

    /* Launch concurrent stop while flush_playback is still blocked in play(). */
    ctrl_simple_req_t sreq = {.g = g2, .done = &stop_done};
    pthread_t t_stop;
    assert(!pthread_create(&t_stop, NULL, ctrl_stop_thread, &sreq));
    xiaotai_delay_ms(10);
    xiaotai_signal_give(&resume);
    assert(xiaotai_signal_take(&flush_done, 1500));
    assert(xiaotai_signal_take(&stop_done, 1500));
    assert(freq.status == XIAOTAI_MEDIA_OK || freq.status == XIAOTAI_MEDIA_STATE);
    assert(sreq.status == XIAOTAI_MEDIA_OK);
    assert(!pthread_join(t_flush, NULL) && !pthread_join(t_inputs, NULL) && !pthread_join(t_stop, NULL));
    hold = false;
    assert(opens == closes && cam_opens == cam_closes);

    xiaotai_signal_deinit(&inputs_done);
    xiaotai_signal_deinit(&flush_done);
    xiaotai_signal_deinit(&stop_done);
}

static xiaotai_frame_result_t discard_video_cb(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    (void)f;
    return XIAOTAI_FRAME_OK;
}

/* Defect 1b: set_inputs(silence) + set_capture(false) + stop() concurrently while
 * audio sink holds lane->busy must not lose wakeups on MEDIA_CONTROL or MEDIA_SWITCH. */
static void test_control_capture_set_inputs_deadlock(uint64_t g)
{
    const xiaotai_media_config_t av = {
        .capture = true, .transmit = true, .decode_audio = true, .playback = true, .video = XIAOTAI_VIDEO_MJPEG};
    xiaotai_signal_t inputs_done, cap_done, stop_done;
    assert(!xiaotai_signal_init(&inputs_done) && !xiaotai_signal_init(&cap_done) && !xiaotai_signal_init(&stop_done));

    held_audio_gen = g;
    assert(!xiaotai_media_prepare(g, &av) && !xiaotai_media_start(g));
    pthread_t t_poll, t_inputs, t_cap, t_stop;
    assert(!pthread_create(&t_poll, NULL, poll_hold_audio_thread, &g));
    assert(xiaotai_signal_take(&entered, 3000));

    ctrl_inputs_req_t ireq = {
        .g = g, .silence = true, .target = XIAOTAI_MEDIA_CAMERA_OFF, .done = &inputs_done};
    assert(!pthread_create(&t_inputs, NULL, ctrl_set_inputs_thread, &ireq));
    int64_t deadline = xiaotai_time_us() + 3000000;
    while (xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, discard_video_cb) != XIAOTAI_FRAME_INACTIVE) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    xiaotai_delay_ms(10);

    ctrl_capture_req_t creq = {.g = g, .transmit = false, .done = &cap_done};
    assert(!pthread_create(&t_cap, NULL, ctrl_set_capture_thread, &creq));
    xiaotai_delay_ms(10);

    ctrl_simple_req_t sreq = {.g = g, .done = &stop_done};
    assert(!pthread_create(&t_stop, NULL, ctrl_stop_thread, &sreq));
    xiaotai_delay_ms(10);

    /* Release the audio sink; all three control waiters must wake and finish cleanly. */
    xiaotai_signal_give(&resume);
    assert(xiaotai_signal_take(&inputs_done, 1500));
    assert(xiaotai_signal_take(&cap_done, 1500));
    assert(xiaotai_signal_take(&stop_done, 1500));
    assert(!pthread_join(t_poll, NULL) && !pthread_join(t_inputs, NULL) && !pthread_join(t_cap, NULL) &&
           !pthread_join(t_stop, NULL));
    assert(ireq.status == XIAOTAI_MEDIA_OK);
    assert(creq.status == XIAOTAI_MEDIA_OK || creq.status == XIAOTAI_MEDIA_STATE);
    assert(sreq.status == XIAOTAI_MEDIA_OK);
    assert(opens == closes && cam_opens == cam_closes);

    xiaotai_signal_deinit(&inputs_done);
    xiaotai_signal_deinit(&cap_done);
    xiaotai_signal_deinit(&stop_done);
}

typedef struct {
    uint64_t g;
    atomic_bool *false_done;
    xiaotai_signal_t *done;
} capture_toggle_req_t;

static void *ctrl_capture_toggle_thread(void *arg)
{
    capture_toggle_req_t *r = arg;
    assert(xiaotai_media_set_capture(r->g, false) == XIAOTAI_MEDIA_OK);
    atomic_store(r->false_done, true);
    assert(xiaotai_media_set_capture(r->g, true) == XIAOTAI_MEDIA_OK);
    xiaotai_signal_give(r->done);
    return NULL;
}

/* Defect 2a: while set_inputs(unmute) is unlocked inside media_refresh_capture_locked(),
 * concurrent set_capture(false)/(true) must wait for inputs_changing instead of mutating
 * epoch/transmit and concurrently re-entering media_refresh_capture_locked(). */
static void test_race_set_inputs_vs_set_capture(uint64_t g)
{
    xiaotai_signal_t inputs_done, cap_done;
    assert(!xiaotai_signal_init(&inputs_done) && !xiaotai_signal_init(&cap_done));

    assert(!xiaotai_media_prepare(g, &cfg) && !xiaotai_media_start(g));
    assert(!xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF));

    atomic_store(&active_mic_opens, 0);
    atomic_store(&max_concurrent_mic_opens, 0);
    atomic_store(&hold_mic_open, true);

    ctrl_inputs_req_t ireq = {
        .g = g, .silence = false, .target = XIAOTAI_MEDIA_CAMERA_OFF, .done = &inputs_done};
    pthread_t t_inputs, t_cap;
    assert(!pthread_create(&t_inputs, NULL, ctrl_set_inputs_thread, &ireq));
    assert(xiaotai_signal_take(&mic_opening, 3000));

    atomic_bool false_done = false;
    capture_toggle_req_t treq = {.g = g, .false_done = &false_done, .done = &cap_done};
    assert(!pthread_create(&t_cap, NULL, ctrl_capture_toggle_thread, &treq));
    xiaotai_delay_ms(30);

    /* set_capture(false) must still be blocked on inputs_changing; no concurrent mic->open(). */
    assert(!atomic_load(&false_done));
    assert(atomic_load(&max_concurrent_mic_opens) == 1);

    atomic_store(&hold_mic_open, false);
    xiaotai_signal_give(&mic_open_resume);
    assert(xiaotai_signal_take(&inputs_done, 2000));
    assert(xiaotai_signal_take(&cap_done, 2000));
    assert(!pthread_join(t_inputs, NULL) && !pthread_join(t_cap, NULL));
    assert(ireq.status == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&max_concurrent_mic_opens) == 1);
    assert(!xiaotai_media_stop(g, 0) && opens == closes);

    xiaotai_signal_deinit(&inputs_done);
    xiaotai_signal_deinit(&cap_done);
}

/* Defect 2b: while set_capture(true) is unlocked inside media_refresh_capture_locked(),
 * concurrent set_inputs() must return BUSY, duplicate set_capture(true) must serialize
 * without re-entering refresh, and stop() must wait instead of freeing the session. */
static void test_race_set_capture_refresh_vs_inputs_and_stop(uint64_t g)
{
    const xiaotai_media_config_t listen_cfg = {.capture = true, .decode_audio = true, .playback = true};
    xiaotai_signal_t cap1_done, cap2_done, stop_done;
    assert(!xiaotai_signal_init(&cap1_done) && !xiaotai_signal_init(&cap2_done) && !xiaotai_signal_init(&stop_done));

    assert(!xiaotai_media_prepare(g, &listen_cfg) && !xiaotai_media_start(g));
    const unsigned mic_opens_before = mic_attempts;
    atomic_store(&active_mic_opens, 0);
    atomic_store(&max_concurrent_mic_opens, 0);
    atomic_store(&hold_mic_open, true);

    ctrl_capture_req_t c1 = {.g = g, .transmit = true, .done = &cap1_done};
    ctrl_capture_req_t c2 = {.g = g, .transmit = true, .done = &cap2_done};
    atomic_bool stop_finished = false;
    ctrl_simple_req_t sreq = {.g = g, .done = &stop_done, .finished = &stop_finished};
    pthread_t t_c1, t_c2, t_stop;

    assert(!pthread_create(&t_c1, NULL, ctrl_set_capture_thread, &c1));
    assert(xiaotai_signal_take(&mic_opening, 3000));

    /* set_inputs must see capture refresh in progress and return BUSY. */
    assert(xiaotai_media_set_inputs(g, true, XIAOTAI_MEDIA_CAMERA_OFF) == XIAOTAI_MEDIA_BUSY);

    /* Duplicate set_capture(true) and stop() must wait until capture refresh finishes. */
    assert(!pthread_create(&t_c2, NULL, ctrl_set_capture_thread, &c2));
    assert(!pthread_create(&t_stop, NULL, ctrl_stop_thread, &sreq));
    xiaotai_delay_ms(30);
    assert(!atomic_load(&stop_finished));
    assert(atomic_load(&max_concurrent_mic_opens) == 1);

    atomic_store(&hold_mic_open, false);
    xiaotai_signal_give(&mic_open_resume);
    assert(xiaotai_signal_take(&cap1_done, 2000));
    assert(xiaotai_signal_take(&cap2_done, 2000));
    assert(xiaotai_signal_take(&stop_done, 2000));
    assert(!pthread_join(t_c1, NULL) && !pthread_join(t_c2, NULL) && !pthread_join(t_stop, NULL));
    assert(c1.status == XIAOTAI_MEDIA_OK);
    assert(c2.status == XIAOTAI_MEDIA_OK || c2.status == XIAOTAI_MEDIA_STATE);
    assert(sreq.status == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&max_concurrent_mic_opens) == 1);
    assert(mic_attempts == mic_opens_before + 1);
    assert(opens == closes);

    xiaotai_signal_deinit(&cap1_done);
    xiaotai_signal_deinit(&cap2_done);
    xiaotai_signal_deinit(&stop_done);
}

int main(int argc, char **argv)
{
    unpaced = argc == 2 && !strcmp(argv[1], "unpaced");
    assert(!xiaotai_hal_init());
    assert(!xiaotai_signal_init(&entered) && !xiaotai_signal_init(&resume));
    assert(!xiaotai_signal_init(&cam_closing) && !xiaotai_signal_init(&cam_close_resume));
    assert(!xiaotai_signal_init(&mic_opening) && !xiaotai_signal_init(&mic_open_resume));
#ifdef TEST_WORKER_WAKE
    probe_audio = argc == 2 && !strcmp(argv[1], "audio_wake");
    probe_video = argc == 2 && !strcmp(argv[1], "video_wake");
    probe_capture = argc == 2 && !strcmp(argv[1], "capture_wake");
    if (probe_audio || probe_video || probe_capture) {
        unpaced = true;
        memset(bytes, 0x80, sizeof bytes);
        xiaotai_media_config_t c = {.capture = probe_capture, .transmit = probe_capture,
                                    .decode_audio = probe_audio, .playback = probe_audio,
                                    .video = probe_video ? XIAOTAI_VIDEO_MJPEG : XIAOTAI_VIDEO_OFF};
        for (uint64_t g = 1; g <= 8; ++g) {
            assert(!xiaotai_media_prepare(g, &c) && !xiaotai_media_start(g));
            if (probe_audio) assert(!xiaotai_media_submit(g, &packet));
            assert(xiaotai_signal_take(&entered, 1000));
            if (g % 2 && probe_capture) {
                assert(!xiaotai_media_set_capture(g, false));
                assert(xiaotai_signal_take(&entered, 1000));
            }
            if (g % 2 && probe_video) assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF));
            if (g % 2 && probe_audio) assert(!xiaotai_media_flush_playback(g));
            assert(!xiaotai_media_stop(g, 0) && opens == closes && cam_opens == cam_closes);
        }
        goto done;
    }
#endif
    if (unpaced) {
        hold = true;
        drain_interleave((drain_t){1, 1, XIAOTAI_MEDIA_TIMEOUT});
        drain_interleave((drain_t){2, 0, XIAOTAI_MEDIA_OK});
        writes = 0;
        hold = false;
        assert(!xiaotai_media_prepare(3, &cfg) && !xiaotai_media_start(3));
        assert(!xiaotai_media_submit(3, &packet));
        assert(!xiaotai_media_stop(3, 1000) && writes == 2);
        goto done;
    }
    if (argc == 2 && !strcmp(argv[1], "terminal")) {
        terminal();
        goto done;
    }
    if (argc == 2 && !strcmp(argv[1], "privacy")) {
        privacy();
        goto done;
    }
    if (argc == 2 && !strcmp(argv[1], "red_flush")) {
        test_control_flush_set_inputs_deadlock(1);
        goto done;
    }
    if (argc == 2 && !strcmp(argv[1], "red_capture_deadlock")) {
        test_control_capture_set_inputs_deadlock(1);
        goto done;
    }
    if (argc == 2 && !strcmp(argv[1], "red_inputs_capture_race")) {
        test_race_set_inputs_vs_set_capture(1);
        goto done;
    }
    if (argc == 2 && !strcmp(argv[1], "red_capture_refresh_race")) {
        test_race_set_capture_refresh_vs_inputs_and_stop(1);
        goto done;
    }
    unsigned v = 999U;
    bool mute = true;
    /* P0-2: Cold start MUST default to 60% unmuted and apply 60% to speaker HAL. */
    assert(!xiaotai_media_get_output(&v, &mute) && v == 60U && !mute);
    volume = 999U;
    assert(!xiaotai_media_prepare(1, &cfg) && !xiaotai_media_start(1));
    assert(volume == 60U);
    /* Explicit set_output(0, false) MUST still silence output to 0%. */
    assert(!xiaotai_media_set_output(0, false));
    assert(!xiaotai_media_get_output(&v, &mute) && v == 0U && !mute);
    memset(bytes, 0x80, sizeof bytes);
    hold = true;
    assert(!xiaotai_media_submit(1, &packet));
    assert(xiaotai_signal_take(&entered, 3000));
    assert(volume == 0U);
    xiaotai_signal_give(&resume);
    assert(!xiaotai_media_stop(1, 2000) && opens == closes);
    hold = false;
    writes = 0;

    assert(xiaotai_media_prepare(0, &cfg) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_prepare(1, NULL) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_play_prompt(0) == XIAOTAI_MEDIA_INVALID);
    assert(xiaotai_media_play_prompt(1) == XIAOTAI_MEDIA_UNSUPPORTED);
    assert(!xiaotai_media_set_output(110, true));
    assert(!xiaotai_media_get_output(&v, &mute) && v == 100 && mute);
    assert(!xiaotai_media_prepare(2, &cfg));
    assert(xiaotai_media_play_prompt(1) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_start(1) == XIAOTAI_MEDIA_STATE);
    fail = true;
    assert(xiaotai_media_start(2) == XIAOTAI_MEDIA_IO && opens == closes);
    fail = false;
    assert(!xiaotai_media_start(2) && volume == 0);
    assert(!xiaotai_media_set_capture(2, false));
    assert(xiaotai_media_take(2, XIAOTAI_FRAME_AUDIO, reject) == XIAOTAI_FRAME_INACTIVE);
    const unsigned previous = speaker_attempts;
    assert(!xiaotai_media_set_capture(2, true));
    assert(speaker_attempts == previous + 1);
    unsigned before = opens;
    assert(!xiaotai_media_flush_playback(2) && opens == before);
    assert(!xiaotai_media_get_output(&v, &mute) && v == 100 && mute);
    int64_t end = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t r;
    do {
        assert(xiaotai_time_us() < end);
        r = xiaotai_media_take(2, XIAOTAI_FRAME_AUDIO, reject);
    } while (r == XIAOTAI_FRAME_AGAIN);
    assert(r == XIAOTAI_FRAME_FAILED);
    assert(!xiaotai_media_set_output(72, false));
    memset(bytes, 0x80, sizeof bytes);
    hold = true;
    assert(!xiaotai_media_submit(2, &packet));
    assert(xiaotai_signal_take(&entered, 3000));
    assert(volume == 72);
    unsigned accepted = 1;
    while ((r = xiaotai_media_submit(2, &packet)) == XIAOTAI_FRAME_OK) assert(++accepted < 100);
    assert(r == XIAOTAI_FRAME_AGAIN && accepted > 1);
    memset(bytes, 0, sizeof bytes);
    xiaotai_signal_give(&resume);
    assert(!xiaotai_media_stop(2, 2000) && writes == accepted * 2 && opens == closes);
    assert(!xiaotai_media_stop(2, 0));
    assert(xiaotai_media_prepare(2, &cfg) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_prepare(3, &cfg));
    assert(!xiaotai_media_enable_loopback(3, true, false) && !xiaotai_media_start(3));
    assert(xiaotai_media_submit(2, &packet) == XIAOTAI_FRAME_INACTIVE);
    gate_interleave();
    assert(!xiaotai_media_stop(3, 0) && opens == closes);
    drain_interleave((drain_t){4, 1, XIAOTAI_MEDIA_TIMEOUT});
    drain_interleave((drain_t){5, 0, XIAOTAI_MEDIA_OK});
    drain_interleave((drain_t){6, 1, XIAOTAI_MEDIA_IO});
    xiaotai_media_config_t silent = {.decode_audio = true};
    assert(!xiaotai_media_prepare(7, &silent));
    assert(xiaotai_media_submit(7, &packet) == XIAOTAI_FRAME_INACTIVE);
    assert(!xiaotai_media_start(7));
    /* A 40 ms PCMA downlink and a 20 ms wideband uplink can both use 320
     * bytes. Only the configured tag may enter this legacy audio queue. */
    uint8_t payload[XIAOTAI_PCMA_DOWN_MAX + 1] = {0};
    xiaotai_media_frame_t down = {.format = XIAOTAI_FRAME_ALAW_16K, .data = payload,
                                  .size = XIAOTAI_ALAW_16K_UP_BYTES};
    assert(xiaotai_media_submit(7, &down) == XIAOTAI_FRAME_INVALID);
    down.format = XIAOTAI_FRAME_OPUS_16K;
    assert(xiaotai_media_submit(7, &down) == XIAOTAI_FRAME_INVALID);
    down.format = XIAOTAI_FRAME_PCMA;
    assert(xiaotai_media_submit(7, &down) == XIAOTAI_FRAME_OK);
    down.size = sizeof payload;
    assert(xiaotai_media_submit(7, &down) == XIAOTAI_FRAME_INVALID);
    packet.size = 1;
    assert(!xiaotai_media_submit(7, &packet));
    assert(!xiaotai_media_stop(7, 1000));
    assert(!xiaotai_media_prepare(8, &cfg) && !xiaotai_media_stop(8, 0));
    privacy();
    camera_audio_start_rollback();
    call_gates();
    test_control_flush_set_inputs_deadlock(13);
    test_control_capture_set_inputs_deadlock(15);
    test_race_set_inputs_vs_set_capture(16);
    test_race_set_capture_refresh_vs_inputs_and_stop(17);
    terminal();
    assert(xiaotai_media_prepare(27, NULL) == XIAOTAI_MEDIA_INVALID);
    const unsigned positions[3][3] = {{0, 1, 4}, {2, 3, 5}, {6, 7, 8}};
    for (unsigned u = 0; u < 3; ++u)
        for (unsigned d = 0; d < 3; ++d)
            ASSERT_HOST(xiaotai_video_duplex_bit(u + 1, d + 1) == (1U << positions[u][d]));
    ASSERT_HOST(!xiaotai_video_duplex_bit(0, 1) && !xiaotai_video_duplex_bit(1, 4));
    const xiaotai_media_config_t unsupported[] = {
        {.video = XIAOTAI_VIDEO_H265}, {.down_video = XIAOTAI_VIDEO_H265},
        {.video = XIAOTAI_VIDEO_MJPEG, .down_video = XIAOTAI_VIDEO_H265},
    };
    for (unsigned i = 0; i < sizeof unsupported / sizeof *unsupported; ++i)
        ASSERT_HOST(xiaotai_media_prepare(28 + i, &unsupported[i]) == XIAOTAI_MEDIA_UNSUPPORTED);
done:
    xiaotai_signal_deinit(&entered);
    xiaotai_signal_deinit(&resume);
    xiaotai_signal_deinit(&cam_closing);
    xiaotai_signal_deinit(&cam_close_resume);
    xiaotai_signal_deinit(&mic_opening);
    xiaotai_signal_deinit(&mic_open_resume);
}
