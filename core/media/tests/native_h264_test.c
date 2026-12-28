// SPDX-License-Identifier: MIT
/* Regression tests for native XIAOTAI_CAMERA_H264 zero-encode passthrough and
 * asynchronous IDR tolerance (500 ms throttled keyframe retry without media_fault). */
#include "xiaotai/board_ops.h"
#include "xiaotai/framework.h"
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/os.h"
#include "xiaotai_os_host.h"
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

static const uint8_t k_idr[] = {
    0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x1E, 0x80,
    0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80,
    0x00, 0x00, 0x01, 0x65, 0x88, 0x84, 0x00, 0x11,
};
static const uint8_t k_delta[] = {0x00, 0x00, 0x01, 0x41, 0x9A, 0x24, 0x6C};
static const uint8_t k_jpeg[] = {0xFF, 0xD8, 0x01, 0x02, 0xFF, 0xD9};

typedef struct {
    const uint8_t *data;
    size_t size;
    uint32_t format;
    bool key;
    int64_t advance_us;
    int64_t captured_us;
    bool wait_gate;
    unsigned expected_key_reqs;
    bool check_key_reqs;
} frame_step_t;

static xiaotai_camera_t g_camera;
static xiaotai_camera_mode_t g_opened_mode;
static xiaotai_task_t g_owner;
static atomic_uint g_powered, g_opened, g_closed, g_borrowed, g_returned;
static atomic_uint g_key_requests;
static atomic_uint g_fault_events;
static xiaotai_signal_t g_sync_done, g_step_waiting, g_step_go;

static const frame_step_t *g_script;
static size_t g_script_len;
static atomic_size_t g_script_pos;
static atomic_bool g_hold_not_found;

typedef enum {
    NORMAL, EMPTY_POLLS, BORROW_ERROR, RELEASE_ERROR, CLOSE_ERROR,
    FLAPPING, OPEN_ERROR, STOP_BACKOFF, STOP_OPEN, TERMINAL
} scenario_t;

/* Only the camera worker mutates these between start and power-off. */
static struct {
    scenario_t scenario;
    unsigned attempts, closes, polls;
    bool isolated;
    int64_t failed_us;
} replay;
static atomic_uint audio_closes, mic_closes, writes, isolated_polls;
static atomic_bool feed_mic;

static xiaotai_err_t isolate(void)
{
    replay.isolated = true;
    replay.failed_us = xiaotai_time_us();
    return XIAOTAI_FAIL;
}

static void on_media_fault(const xiaotai_event_t *event, void *ctx)
{
    (void)ctx;
    assert(event && event->data && event->size == sizeof(uint64_t));
    atomic_fetch_add(&g_fault_events, 1U);
}

static xiaotai_err_t observer_init(void)
{
    return xiaotai_event_subscribe("media.fault", on_media_fault, NULL);
}

static void sync_job(void *ctx)
{
    (void)ctx;
    xiaotai_signal_give(&g_sync_done);
}

static void flush_events(void)
{
    assert(xiaotai_run(sync_job, NULL) == XIAOTAI_OK);
    assert(xiaotai_signal_take(&g_sync_done, 3000));
}

static xiaotai_err_t cam_power(void *self, bool on)
{
    (void)self;
    if (on) {
        assert(atomic_load(&g_powered) == 0U);
        atomic_store(&g_powered, 1U);
        assert(xiaotai_task_borrow_current(&g_owner) == XIAOTAI_OK);
    } else {
        assert(atomic_load(&g_powered) == 1U);
        assert(atomic_load(&g_opened) == atomic_load(&g_closed));
        assert(xiaotai_task_is_current(&g_owner));
        atomic_store(&g_powered, 0U);
    }
    return XIAOTAI_OK;
}

static xiaotai_err_t cam_open(void *self, const xiaotai_camera_mode_t *mode)
{
    (void)self;
    assert(atomic_load(&g_powered) == 1U && xiaotai_task_is_current(&g_owner));
    assert(g_borrowed == g_returned && g_opened == g_closed && !replay.isolated);
    unsigned retry = replay.attempts++;
    /* Even a failed camera open needs close before another attempt (hal.h). */
    atomic_fetch_add(&g_opened, 1U);
    if (retry) {
        assert(retry <= 3);
        assert(mode->width == g_opened_mode.width && mode->height == g_opened_mode.height);
        assert(mode->format == g_opened_mode.format && mode->fps == g_opened_mode.fps);
        assert(xiaotai_time_us() - replay.failed_us >= (20000LL << (retry - 1)) - 1000);
        if (replay.scenario == TERMINAL) return XIAOTAI_ERR_INVALID_STATE;
        if (replay.scenario == STOP_OPEN) {
            xiaotai_signal_give(&g_step_waiting);
            assert(xiaotai_signal_take(&g_step_go, 3000));
        }
        if (replay.scenario == OPEN_ERROR || replay.scenario == STOP_BACKOFF) {
            replay.failed_us = xiaotai_time_us();
            if (replay.scenario == STOP_BACKOFF && retry == 2) xiaotai_signal_give(&g_step_waiting);
            return XIAOTAI_FAIL;
        }
    }
    g_opened_mode = *mode;
    return XIAOTAI_OK;
}

static xiaotai_err_t cam_close(void *self)
{
    (void)self;
    assert(atomic_load(&g_borrowed) == atomic_load(&g_returned));
    assert(xiaotai_task_is_current(&g_owner));
    assert(g_opened == g_closed + 1U);
    ++replay.closes;
    if (replay.scenario == CLOSE_ERROR && replay.closes == 1) return XIAOTAI_FAIL;
    replay.isolated = false;
    atomic_fetch_add(&g_closed, 1U);
    return XIAOTAI_OK;
}

static xiaotai_err_t cam_request_keyframe(void *self)
{
    (void)self;
    assert(atomic_load(&g_powered) == 1U && xiaotai_task_is_current(&g_owner));
    /* Never request a keyframe while a camera frame is still on loan. */
    assert(atomic_load(&g_borrowed) == atomic_load(&g_returned));
    atomic_fetch_add(&g_key_requests, 1U);
    return XIAOTAI_OK;
}

static xiaotai_err_t cam_borrow(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    assert(atomic_load(&g_borrowed) == atomic_load(&g_returned));
    assert(xiaotai_task_is_current(&g_owner));
    if (atomic_load(&g_hold_not_found)) return XIAOTAI_ERR_NOT_FOUND;

    const size_t pos = atomic_load(&g_script_pos);
    ++replay.polls;
    if (replay.isolated) {
        ++isolated_polls;
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (replay.scenario == EMPTY_POLLS) {
        static const xiaotai_err_t empty[] = {XIAOTAI_ERR_NOT_FOUND, XIAOTAI_ERR_TIMEOUT, XIAOTAI_ERR_BUSY};
        if (replay.polls <= 3) return empty[replay.polls - 1];
    } else if (replay.scenario == FLAPPING ||
               (replay.scenario >= CLOSE_ERROR && replay.attempts == 1) ||
               (replay.scenario == BORROW_ERROR && pos == 1 && replay.attempts == 1)) {
        return isolate();
    }
    if (!g_script || pos >= g_script_len) return XIAOTAI_ERR_NOT_FOUND;

    const frame_step_t *step = &g_script[pos];
    if (step->wait_gate) {
        xiaotai_signal_give(&g_step_waiting);
        assert(xiaotai_signal_take(&g_step_go, 3000));
    }
    if (step->check_key_reqs) {
        assert(atomic_load(&g_key_requests) == step->expected_key_reqs);
    }
    if (step->advance_us > 0) {
        xiaotai_os_host_advance_us(step->advance_us);
    }
    atomic_store(&g_script_pos, pos + 1U);
    atomic_fetch_add(&g_borrowed, 1U);

    *frame = (xiaotai_camera_frame_t){
        .data = step->data,
        .size = step->size,
        .width = g_opened_mode.width,
        .height = g_opened_mode.height,
        .rows = g_opened_mode.height,
        .format = step->format ? step->format : g_opened_mode.format,
        .captured_us = step->captured_us,
        .key = step->key,
    };
    return XIAOTAI_OK;
}

static xiaotai_err_t cam_release(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    (void)frame;
    assert(atomic_load(&g_borrowed) == atomic_load(&g_returned) + 1U);
    assert(xiaotai_task_is_current(&g_owner));
    atomic_fetch_add(&g_returned, 1U);
    if (replay.scenario == RELEASE_ERROR && replay.attempts == 1) return isolate();
    return XIAOTAI_OK;
}

static const xiaotai_camera_t *board_camera(void *self, size_t index)
{
    (void)self;
    return index == 0U ? &g_camera : NULL;
}

static xiaotai_err_t audio_open(void *self)
{
    (void)self;
    return XIAOTAI_OK;
}

static xiaotai_err_t audio_close(void *self)
{
    (void)self;
    ++audio_closes;
    return XIAOTAI_OK;
}

static xiaotai_err_t mic_close(void *self)
{
    ++mic_closes;
    return audio_close(self);
}

static xiaotai_err_t record(void *self, void *data, size_t capacity, size_t *size)
{
    (void)self;
    xiaotai_delay_ms(10);
    if (!feed_mic) return XIAOTAI_ERR_TIMEOUT;
    memset(data, 0x22, capacity);
    *size = capacity;
    return XIAOTAI_OK;
}

static xiaotai_err_t play(void *self, void *data, size_t size)
{
    (void)self;
    if (size && ((int16_t *)data)[0] > 0) ++writes;
    return XIAOTAI_OK;
}

static xiaotai_err_t volume(void *self, uint8_t percent)
{
    (void)percent;
    return audio_open(self);
}

static const xiaotai_audio_input_t *input(void *self, size_t index)
{
    (void)self;
    static const xiaotai_audio_input_t mic = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100, .group = 1},
        .open = audio_open, .close = mic_close, .read = record};
    return index ? NULL : &mic;
}

static const xiaotai_audio_output_t *output(void *self, size_t index)
{
    (void)self;
    static const xiaotai_audio_output_t speaker = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 160, .group = 1, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = audio_open, .close = audio_close, .write = play, .set_volume = volume};
    return index ? NULL : &speaker;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.camera = board_camera, .audio_input = input, .audio_output = output};
    return &board;
}

typedef struct {
    xiaotai_frame_format_t format;
    const uint8_t *data;
    size_t size;
    uint32_t timestamp_ms;
    bool key;
} captured_frame_t;

static captured_frame_t g_last_frame;
static bool g_reject_next;

static xiaotai_frame_result_t capture_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    g_last_frame = (captured_frame_t){
        .format = f->format,
        .data = f->data,
        .size = f->size,
        .timestamp_ms = f->timestamp_ms,
        .key = f->key,
    };
    if (g_reject_next) {
        g_reject_next = false;
        return XIAOTAI_FRAME_FAILED;
    }
    return XIAOTAI_FRAME_OK;
}

static xiaotai_frame_result_t poll_one_result(uint64_t gen)
{
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    xiaotai_frame_result_t r;
    do {
        assert(xiaotai_time_us() < deadline);
        r = xiaotai_media_take(gen, XIAOTAI_FRAME_VIDEO, capture_sink);
        if (r == XIAOTAI_FRAME_AGAIN) xiaotai_delay_ms(1);
    } while (r == XIAOTAI_FRAME_AGAIN);
    return r;
}

static void poll_one(uint64_t gen)
{
    assert(poll_one_result(gen) == XIAOTAI_FRAME_OK);
}

static void wait_key_requests(unsigned expected)
{
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(&g_key_requests) < expected) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    assert(atomic_load(&g_key_requests) == expected);
}

static void wait_script_pos(size_t expected)
{
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(&g_script_pos) < expected) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
}

static void reset_camera(uint32_t formats, bool with_req_key)
{
    memset(&replay, 0, sizeof replay);
    g_camera = (xiaotai_camera_t){
        .desc =
            {
                .formats = formats,
                .max_width = 640,
                .max_height = 480,
                .max_fps = 20,
                .rotation = 1,
            },
        .set_power = cam_power,
        .open = cam_open,
        .close = cam_close,
        .borrow = cam_borrow,
        .release = cam_release,
        .request_keyframe = with_req_key ? cam_request_keyframe : NULL,
    };
    g_script = NULL;
    g_script_len = 0;
    atomic_store(&g_script_pos, 0U);
    atomic_store(&g_hold_not_found, false);
    atomic_store(&g_key_requests, 0U);
    atomic_store(&g_fault_events, 0U);
}

static void test_capabilities_no_external_encoder(void)
{
    reset_camera(XIAOTAI_CAMERA_H264, true);

    xiaotai_media_video_capabilities_t caps = {0};
    assert(xiaotai_media_get_video_capabilities(&caps) == XIAOTAI_MEDIA_OK);
    assert(caps.up_mask == (1u << XIAOTAI_VIDEO_H264));
    assert(caps.down_mask == 0U);
    assert(caps.duplex_mask == 0U);
    assert(caps.up_width == 640U && caps.up_height == 480U);
    assert(caps.up_rotation_deg == 90U);
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_H264);

    /* MJPEG is not supported when camera only exposes native H.264. */
    const xiaotai_media_config_t mjpeg_cfg = {.video = XIAOTAI_VIDEO_MJPEG};
    assert(xiaotai_media_prepare(1, &mjpeg_cfg) == XIAOTAI_MEDIA_UNSUPPORTED);
}

static void test_startup_async_idr_throttle_and_rtc_key(void)
{
    reset_camera(XIAOTAI_CAMERA_H264, true);

    /* Frames 0..3: transitional P-frames before first IDR:
     *   - startup triggers request_keyframe #1 before first borrow
     *   - frame 0 (+100ms < 500ms): dropped, no retry, no fault
     *   - frame 1 (+250ms, total ~350ms < 500ms): dropped, no retry, no fault
     *   - frame 2 (+200ms, total >=550ms >= 500ms): dropped, triggers retry #2, no fault
     *   - frame 3 (+100ms < 500ms after #2): dropped, no retry, no fault
     * Frame 4: IDR -> delivered
     * Frame 5: P-frame -> delivered
     * Frame 6 (gated): mid-stream RTC_KEY requested during borrow -> P-frame dropped, retry #3
     * Frame 7 (+150ms < 500ms): dropped, no retry
     * Frame 8 (+400ms >= 550ms): dropped, triggers retry #4
     * Frame 9: IDR -> delivered
     * Frame 10: P-frame -> delivered
     */
    const frame_step_t steps[] = {
        {k_delta, sizeof k_delta, 0, false, 100000, 100000, false, 1U, true},
        {k_delta, sizeof k_delta, 0, false, 250000, 350000, false, 1U, true},
        {k_delta, sizeof k_delta, 0, false, 200000, 550000, false, 1U, true},
        {k_delta, sizeof k_delta, 0, false, 100000, 650000, false, 2U, true},
        {k_idr, sizeof k_idr, 0, true, 50000, 700000, false, 2U, true},
        {k_delta, sizeof k_delta, 0, false, 50000, 750000, false, 2U, true},
        {k_delta, sizeof k_delta, 0, false, 50000, 800000, true, 2U, true},
        {k_delta, sizeof k_delta, 0, false, 150000, 950000, false, 3U, true},
        {k_delta, sizeof k_delta, 0, false, 400000, 1350000, false, 3U, true},
        {k_idr, sizeof k_idr, 0, true, 50000, 1400000, false, 4U, true},
        {k_delta, sizeof k_delta, 0, false, 50000, 1450000, false, 4U, true},
    };
    g_script = steps;
    g_script_len = sizeof steps / sizeof steps[0];

    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(xiaotai_media_prepare(2, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(2) == XIAOTAI_MEDIA_OK);
    assert(g_opened_mode.format == XIAOTAI_CAMERA_H264);

    /* First frame delivered MUST be frame 4 (IDR), skipping frames 0..3 cleanly. */
    poll_one(2);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264);
    assert(g_last_frame.key == true);
    assert(g_last_frame.data == k_idr && g_last_frame.size == sizeof k_idr);
    assert(g_last_frame.timestamp_ms == 700U);
    assert(atomic_load(&g_key_requests) == 2U);

    /* Next frame delivered MUST be frame 5 (P-frame). */
    poll_one(2);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264);
    assert(g_last_frame.key == false);
    assert(g_last_frame.data == k_delta && g_last_frame.size == sizeof k_delta);
    assert(g_last_frame.timestamp_ms == 750U);

    /* Park worker at frame 6 gate, request mid-stream keyframe (RTC_KEY), then release. */
    assert(xiaotai_signal_take(&g_step_waiting, 3000));
    assert(xiaotai_media_request_key(2) == XIAOTAI_MEDIA_OK);
    xiaotai_signal_give(&g_step_go);

    /* Next frame delivered MUST be frame 9 (IDR), skipping transitional P-frames 6..8. */
    poll_one(2);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264);
    assert(g_last_frame.key == true);
    assert(g_last_frame.data == k_idr && g_last_frame.size == sizeof k_idr);
    assert(g_last_frame.timestamp_ms == 1400U);
    assert(atomic_load(&g_key_requests) == 4U);

    /* Subsequent P-frame (frame 10) resumes normal passthrough. */
    poll_one(2);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264);
    assert(g_last_frame.key == false);
    assert(g_last_frame.data == k_delta && g_last_frame.size == sizeof k_delta);
    assert(g_last_frame.timestamp_ms == 1450U);

    xiaotai_media_diagnostics_t diag = {0};
    assert(xiaotai_media_get_diagnostics(2, &diag) == XIAOTAI_MEDIA_OK);
    assert(diag.raw_frames == 11U);
    assert(diag.video_drops == 7U); /* 4 startup P-frames + 3 RTC_KEY transitional P-frames */

    /* Test RTC_KEY arriving while camera has no frame ready (NOT_FOUND): must trigger
     * request_keyframe immediately at loop top without waiting for a P-frame. */
    atomic_store(&g_hold_not_found, true);
    assert(xiaotai_media_request_key(2) == XIAOTAI_MEDIA_OK);
    wait_key_requests(5U);

    flush_events();
    assert(atomic_load(&g_fault_events) == 0U);
    assert(xiaotai_media_stop(2, 0) == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&g_powered) == 0U);
    assert(atomic_load(&g_opened) == atomic_load(&g_closed));
    assert(atomic_load(&g_borrowed) == atomic_load(&g_returned));
}

static void test_restart_reset_and_null_request_keyframe(void)
{
    /* Session 3 starts immediately after session 2 without advancing the clock by 500ms;
     * state MUST be freshly reset so request_keyframe fires immediately on start.
     * Also verify that a sink rejection (XIAOTAI_FRAME_FAILED) triggers a fresh keyframe
     * request and drops transitional P-frames without raising media_fault. */
    reset_camera(XIAOTAI_CAMERA_H264, true);
    const frame_step_t steps_s3[] = {
        {k_idr, sizeof k_idr, 0, true, 0, 2000000, false, 1U, true},
        {k_delta, sizeof k_delta, 0, false, 50000, 2050000, false, 2U, true},
        {k_idr, sizeof k_idr, 0, true, 50000, 2100000, false, 2U, true},
    };
    g_script = steps_s3;
    g_script_len = sizeof steps_s3 / sizeof steps_s3[0];

    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(xiaotai_media_prepare(3, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(3) == XIAOTAI_MEDIA_OK);
    g_reject_next = true;
    assert(poll_one_result(3) == XIAOTAI_FRAME_FAILED);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264 && g_last_frame.key == true);
    /* After sink failure, transitional P-frame is dropped and next delivered frame is IDR. */
    poll_one(3);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264 && g_last_frame.key == true);
    assert(g_last_frame.timestamp_ms == 2100U);
    assert(atomic_load(&g_key_requests) == 2U);
    flush_events();
    assert(atomic_load(&g_fault_events) == 0U);
    assert(xiaotai_media_stop(3, 0) == XIAOTAI_MEDIA_OK);

    /* Session 4: camera with request_keyframe == NULL still drops initial P-frames cleanly
     * without crashing or faulting, then delivers the periodic IDR and subsequent P-frame. */
    reset_camera(XIAOTAI_CAMERA_H264, false);
    const frame_step_t steps_s4[] = {
        {k_delta, sizeof k_delta, 0, false, 100000, 2100000, false, 0U, false},
        {k_delta, sizeof k_delta, 0, false, 600000, 2700000, false, 0U, false},
        {k_idr, sizeof k_idr, 0, true, 50000, 2750000, false, 0U, false},
        {k_delta, sizeof k_delta, 0, false, 50000, 2800000, false, 0U, false},
    };
    g_script = steps_s4;
    g_script_len = sizeof steps_s4 / sizeof steps_s4[0];
    assert(xiaotai_media_prepare(4, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(4) == XIAOTAI_MEDIA_OK);
    poll_one(4);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264 && g_last_frame.key == true);
    poll_one(4);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264 && g_last_frame.key == false);
    flush_events();
    assert(atomic_load(&g_fault_events) == 0U);
    assert(xiaotai_media_stop(4, 0) == XIAOTAI_MEDIA_OK);
}

static void test_empty_frame_fault_and_jpeg_regression(void)
{
    /* Session 5: empty (0-length) native H.264 frame MUST still raise media_fault. */
    reset_camera(XIAOTAI_CAMERA_H264, true);
    const frame_step_t steps_bad[] = {
        {k_delta, 0U, 0, false, 0, 3000000, false, 0U, false},
    };
    g_script = steps_bad;
    g_script_len = 1U;
    const xiaotai_media_config_t h264_cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(xiaotai_media_prepare(5, &h264_cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(5) == XIAOTAI_MEDIA_OK);
    wait_script_pos(1U);
    /* Wait briefly for worker to record media_fault and release the frame. */
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (atomic_load(&g_fault_events) == 0U) {
        flush_events();
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    assert(xiaotai_media_stop(5, 0) == XIAOTAI_MEDIA_IO);

    /* Session 6: malformed non-Annex-B native H.264 frame MUST also raise media_fault. */
    static const uint8_t k_garbage[] = {0x12, 0x34, 0x56, 0x78};
    reset_camera(XIAOTAI_CAMERA_H264, true);
    const frame_step_t steps_corrupt[] = {
        {k_garbage, sizeof k_garbage, 0, false, 0, 3050000, false, 0U, false},
    };
    g_script = steps_corrupt;
    g_script_len = 1U;
    assert(xiaotai_media_prepare(6, &h264_cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(6) == XIAOTAI_MEDIA_OK);
    wait_script_pos(1U);
    const int64_t deadline2 = xiaotai_time_us() + 3000000LL;
    while (atomic_load(&g_fault_events) == 0U) {
        flush_events();
        assert(xiaotai_time_us() < deadline2);
        xiaotai_delay_ms(1);
    }
    assert(xiaotai_media_stop(6, 0) == XIAOTAI_MEDIA_IO);

    /* Session 7: dual-format camera (H.264 + JPEG) retains zero-regression JPEG passthrough. */
    reset_camera(XIAOTAI_CAMERA_H264 | XIAOTAI_CAMERA_JPEG, true);
    xiaotai_media_video_capabilities_t caps = {0};
    assert(xiaotai_media_get_video_capabilities(&caps) == XIAOTAI_MEDIA_OK);
    assert(caps.up_mask == ((1u << XIAOTAI_VIDEO_H264) | (1u << XIAOTAI_VIDEO_MJPEG)));
    assert(xiaotai_media_get_preferred_video_mode() == XIAOTAI_VIDEO_H264);

    const frame_step_t steps_jpeg[] = {
        {k_jpeg, sizeof k_jpeg, XIAOTAI_CAMERA_JPEG, false, 0, 3100000, false, 0U, false},
    };
    g_script = steps_jpeg;
    g_script_len = 1U;
    const xiaotai_media_config_t mjpeg_cfg = {.video = XIAOTAI_VIDEO_MJPEG};
    assert(xiaotai_media_prepare(7, &mjpeg_cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(7) == XIAOTAI_MEDIA_OK);
    assert(g_opened_mode.format == XIAOTAI_CAMERA_JPEG);
    poll_one(7);
    assert(g_last_frame.format == XIAOTAI_FRAME_MJPEG);
    assert(g_last_frame.key == true);
    assert(g_last_frame.data == k_jpeg && g_last_frame.size == sizeof k_jpeg);
    assert(atomic_load(&g_key_requests) == 0U);
    flush_events();
    assert(atomic_load(&g_fault_events) == 0U);
    assert(xiaotai_media_stop(7, 0) == XIAOTAI_MEDIA_OK);
    assert(atomic_load(&g_powered) == 0U);
    assert(atomic_load(&g_opened) == atomic_load(&g_closed));
    assert(atomic_load(&g_borrowed) == atomic_load(&g_returned));
}

static void test_native_h264_voip_profile_resolution(void)
{
    const xiaotai_media_config_t h264_cfg = {.video = XIAOTAI_VIDEO_H264};
    const frame_step_t steps_ok[] = {
        {k_idr, sizeof k_idr, 0, true, 0, 4000000, false, 1U, true},
    };

    /* Session 8: camera covering 320x240 with max_fps=20 under XIAOTAI_H264_VOIP
     * MUST open at 320x240 @ 15 fps. */
    reset_camera(XIAOTAI_CAMERA_H264, true);
    g_camera.desc.min_width = 320;
    g_camera.desc.min_height = 240;
    g_camera.desc.max_width = 640;
    g_camera.desc.max_height = 480;
    g_camera.desc.max_fps = 20;
    g_script = steps_ok;
    g_script_len = 1U;
    assert(xiaotai_media_prepare_profile(8, &h264_cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) ==
           XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(8) == XIAOTAI_MEDIA_OK);
    assert(g_opened_mode.format == XIAOTAI_CAMERA_H264);
    assert(g_opened_mode.width == 320U && g_opened_mode.height == 240U && g_opened_mode.fps == 15U);
    poll_one(8);
    assert(g_last_frame.format == XIAOTAI_FRAME_H264 && g_last_frame.key == true);
    assert(xiaotai_media_stop(8, 0) == XIAOTAI_MEDIA_OK);

    /* Session 9: camera with lower max_fps=10 preserves 10 fps under XIAOTAI_H264_VOIP. */
    reset_camera(XIAOTAI_CAMERA_H264, true);
    g_camera.desc.min_width = 320;
    g_camera.desc.min_height = 240;
    g_camera.desc.max_fps = 10;
    g_script = steps_ok;
    g_script_len = 1U;
    assert(xiaotai_media_prepare_profile(9, &h264_cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) ==
           XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(9) == XIAOTAI_MEDIA_OK);
    assert(g_opened_mode.width == 320U && g_opened_mode.height == 240U && g_opened_mode.fps == 10U);
    poll_one(9);
    assert(xiaotai_media_stop(9, 0) == XIAOTAI_MEDIA_OK);

    /* Session 10: camera with unknown max_fps=0 hints 15 fps under XIAOTAI_H264_VOIP. */
    reset_camera(XIAOTAI_CAMERA_H264, true);
    g_camera.desc.min_width = 320;
    g_camera.desc.min_height = 240;
    g_camera.desc.max_fps = 0;
    g_script = steps_ok;
    g_script_len = 1U;
    assert(xiaotai_media_prepare_profile(10, &h264_cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) ==
           XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(10) == XIAOTAI_MEDIA_OK);
    assert(g_opened_mode.width == 320U && g_opened_mode.height == 240U && g_opened_mode.fps == 15U);
    poll_one(10);
    assert(xiaotai_media_stop(10, 0) == XIAOTAI_MEDIA_OK);

    /* Session 11: camera whose min resolution exceeds 320x240 safely falls back to max size. */
    reset_camera(XIAOTAI_CAMERA_H264, true);
    g_camera.desc.min_width = 640;
    g_camera.desc.min_height = 480;
    g_camera.desc.max_width = 640;
    g_camera.desc.max_height = 480;
    g_camera.desc.max_fps = 20;
    g_script = steps_ok;
    g_script_len = 1U;
    assert(xiaotai_media_prepare_profile(11, &h264_cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_VOIP) ==
           XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(11) == XIAOTAI_MEDIA_OK);
    assert(g_opened_mode.width == 640U && g_opened_mode.height == 480U && g_opened_mode.fps == 20U);
    poll_one(11);
    assert(xiaotai_media_stop(11, 0) == XIAOTAI_MEDIA_OK);

    /* Session 12: XIAOTAI_H264_LIVE keeps 640x480 @ max_fps zero-regression even when
     * camera also supports 320x240. */
    reset_camera(XIAOTAI_CAMERA_H264, true);
    g_camera.desc.min_width = 320;
    g_camera.desc.min_height = 240;
    g_camera.desc.max_width = 640;
    g_camera.desc.max_height = 480;
    g_camera.desc.max_fps = 20;
    g_script = steps_ok;
    g_script_len = 1U;
    assert(xiaotai_media_prepare_profile(12, &h264_cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE) ==
           XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(12) == XIAOTAI_MEDIA_OK);
    assert(g_opened_mode.width == 640U && g_opened_mode.height == 480U && g_opened_mode.fps == 20U);
    poll_one(12);
    assert(xiaotai_media_stop(12, 0) == XIAOTAI_MEDIA_OK);
}

static void start_replay(uint64_t gen, scenario_t scenario, bool audio)
{
    reset_camera(XIAOTAI_CAMERA_H264, true);
    replay.scenario = scenario;
    feed_mic = false;
    mic_closes = audio_closes = writes = 0;
    isolated_polls = 0;
    static const frame_step_t frames[] = {
        {k_idr, sizeof k_idr, 0, true, 0, 5000000, false, 1U, true},
        {k_delta, sizeof k_delta, 0, false, 0, 5050000, false, 2U, true},
        {k_idr, sizeof k_idr, 0, true, 0, 5100000, false, 2U, true},
    };
    if (scenario == BORROW_ERROR || scenario == RELEASE_ERROR || scenario == EMPTY_POLLS) {
        g_script = frames;
        g_script_len = scenario == EMPTY_POLLS ? 1 : 3;
    }
    const xiaotai_media_config_t cfg = {
        .video = XIAOTAI_VIDEO_H264, .capture = audio, .transmit = audio, .decode_audio = audio, .playback = audio};
    assert(xiaotai_media_prepare(gen, &cfg) == XIAOTAI_MEDIA_OK);
    assert(xiaotai_media_start(gen) == XIAOTAI_MEDIA_OK);
}

static void check_stopped(uint64_t gen, unsigned attempts)
{
    flush_events();
    assert(g_fault_events == (replay.scenario == EMPTY_POLLS ? 0U : 1U));
    assert(!g_powered && g_opened == g_closed && g_borrowed == g_returned);
    assert(replay.attempts == attempts);
    assert(!isolated_polls);
    assert(xiaotai_media_take(gen, XIAOTAI_FRAME_VIDEO, capture_sink) == XIAOTAI_FRAME_INACTIVE);
}

static void test_recovery(uint64_t gen, scenario_t scenario)
{
    start_replay(gen, scenario, false);
    poll_one(gen);
    assert(g_last_frame.key && g_last_frame.timestamp_ms == 5000);
    /* The first new borrow must already have seen a fresh key request.
     * Its transitional delta must not reach the same-generation sink. */
    const int64_t deadline = xiaotai_time_us() + 3000000;
    while (g_script_pos == 1U) {
        assert(!isolated_polls && "borrow retried on isolated queue before close");
        assert(xiaotai_time_us() < deadline && "isolated camera never reopened");
        xiaotai_delay_ms(1);
    }
    poll_one(gen);
    assert(g_last_frame.key && g_last_frame.timestamp_ms == 5100);
    assert(xiaotai_media_stop(gen, 0) == XIAOTAI_MEDIA_IO);
    check_stopped(gen, 2);
}

static void test_no_reopen_on_empty(void)
{
    start_replay(15, EMPTY_POLLS, false);
    poll_one(15);
    assert(g_last_frame.timestamp_ms == 5000);
    assert(xiaotai_media_stop(15, 0) == XIAOTAI_MEDIA_OK);
    check_stopped(15, 1);
}

static void test_close_barrier(void)
{
    const unsigned before = g_closed;
    start_replay(16, CLOSE_ERROR, false);
    const int64_t deadline = xiaotai_time_us() + 3000000;
    while (g_closed == before && g_powered) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    assert(xiaotai_media_stop(16, 0) == XIAOTAI_MEDIA_IO);
    assert(replay.closes >= 2 && replay.attempts <= 2);
    check_stopped(16, replay.closes - 1);
}

static void check_duplex(uint64_t gen)
{
    const int64_t deadline = xiaotai_time_us() + 3000000;
    feed_mic = true;
    xiaotai_frame_result_t result;
    do {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
        result = xiaotai_media_take(gen, XIAOTAI_FRAME_AUDIO, capture_sink);
    } while (result == XIAOTAI_FRAME_AGAIN);
    assert(result == XIAOTAI_FRAME_OK && g_last_frame.format == XIAOTAI_FRAME_PCMA && g_last_frame.size == 160);
    uint8_t bytes[160];
    memset(bytes, 0x80, sizeof bytes);
    const xiaotai_media_frame_t packet = {.format = XIAOTAI_FRAME_PCMA, .data = bytes, .size = sizeof bytes};
    assert(xiaotai_media_submit(gen, &packet) == XIAOTAI_FRAME_OK);
    while (!writes) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    assert(!audio_closes);
}

static xiaotai_frame_result_t silent_audio(uint64_t g, const xiaotai_media_frame_t *frame)
{
    assert(g == 21 && frame->format == XIAOTAI_FRAME_PCMA && frame->size == 160);
    for (size_t i = 0; i < frame->size; ++i) assert(frame->data[i] == 0xd5);
    return XIAOTAI_FRAME_OK;
}

static void test_inputs(void)
{
    const xiaotai_media_camera_gate_t off = XIAOTAI_MEDIA_CAMERA_OFF, live = XIAOTAI_MEDIA_CAMERA_LIVE;
    start_replay(21, EMPTY_POLLS, true);
    poll_one(21);
    assert(g_last_frame.key);
    assert(xiaotai_media_set_inputs(20, false, off) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_set_inputs(21, false, live) && g_powered);
    assert(!xiaotai_media_set_inputs(21, false, off));
    assert(!g_powered && g_opened == g_closed && g_borrowed == g_returned);
    assert(!xiaotai_media_set_inputs(21, false, off));
    assert(poll_one_result(21) == XIAOTAI_FRAME_INACTIVE);
    check_duplex(21);
    assert(!xiaotai_media_set_inputs(21, true, off));
    const int64_t deadline = xiaotai_time_us() + 3000000;
    xiaotai_frame_result_t r;
    do {
        assert(xiaotai_time_us() < deadline);
        r = xiaotai_media_take(21, XIAOTAI_FRAME_AUDIO, silent_audio);
    } while (r == XIAOTAI_FRAME_AGAIN);
    assert(r == XIAOTAI_FRAME_OK);

    /* Resume with a delta before the new IDR. Neither stale pixels nor
     * the delta may cross the gate. */
    g_script_len = 3;
    unsigned opens = g_opened;
    assert(!xiaotai_media_set_inputs(21, false, live));
    assert(!xiaotai_media_set_inputs(21, false, live));
    poll_one(21);
    assert(g_opened == opens + 1 && g_last_frame.key && g_last_frame.timestamp_ms == 5100);
    assert(!xiaotai_media_set_inputs(21, false, off));
    /* Only the unmute cycles RX. Neither the repeated request nor
     * camera off may close another route, especially the speaker. */
    assert(mic_closes == 1 && audio_closes == 1 && !g_powered);
    assert(!xiaotai_media_stop(21, 0));
    assert(mic_closes == 2 && audio_closes == 3 && g_opened == g_closed && g_borrowed == g_returned);
}

static void test_video_only_shutdown(uint64_t gen, scenario_t scenario)
{
    start_replay(gen, scenario, true);
    const int64_t deadline = xiaotai_time_us() + 3000000;
    while (g_powered) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    assert(replay.polls == (scenario == FLAPPING ? 4U : 1U));
    assert(xiaotai_media_take(gen, XIAOTAI_FRAME_VIDEO, capture_sink) == XIAOTAI_FRAME_AGAIN);
    /* No pre-fault queued audio can satisfy either direction. */
    check_duplex(gen);
    assert(xiaotai_media_stop(gen, 0) == XIAOTAI_MEDIA_IO);
    assert(audio_closes == 2);
    check_stopped(gen, scenario == TERMINAL ? 2 : 4);
}

static void *stop_video(void *arg)
{
    assert(xiaotai_media_stop(*(uint64_t *)arg, 0) == XIAOTAI_MEDIA_IO);
    return NULL;
}

static void test_stop_priority(void)
{
    start_replay(19, STOP_BACKOFF, false);
    assert(xiaotai_signal_take(&g_step_waiting, 3000));
    xiaotai_delay_ms(5); /* third retry is due after 80 ms */
    const int64_t start = xiaotai_time_us();
    assert(xiaotai_media_stop(19, 0) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_time_us() - start < 65000);
    check_stopped(19, 3);
    assert(replay.polls == 1);

    uint64_t gen = 20;
    start_replay(gen, STOP_OPEN, false);
    assert(xiaotai_signal_take(&g_step_waiting, 3000));
    pthread_t controller;
    assert(!pthread_create(&controller, NULL, stop_video, &gen));
    const int64_t deadline = xiaotai_time_us() + 3000000;
    while (xiaotai_media_take(gen, XIAOTAI_FRAME_VIDEO, capture_sink) != XIAOTAI_FRAME_INACTIVE) {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
    }
    xiaotai_signal_give(&g_step_go);
    assert(!pthread_join(controller, NULL));
    check_stopped(gen, 2);
    assert(replay.polls == 1 && g_key_requests == 1);
}

int main(void)
{
    assert(xiaotai_hal_init() == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_sync_done) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_step_waiting) == XIAOTAI_OK);
    assert(xiaotai_signal_init(&g_step_go) == XIAOTAI_OK);

    static const xiaotai_module_t observer = {.name = "native_h264_test", .init = observer_init};
    static const xiaotai_module_t *const modules[] = {&observer};
    const xiaotai_framework_config_t fw = {
        .modules = modules,
        .module_count = 1,
        .queue_depth = 64,
    };
    assert(xiaotai_framework_start(&fw) == XIAOTAI_OK);

    test_capabilities_no_external_encoder();
    test_startup_async_idr_throttle_and_rtc_key();
    test_restart_reset_and_null_request_keyframe();
    test_empty_frame_fault_and_jpeg_regression();
    test_native_h264_voip_profile_resolution();
    test_recovery(13, BORROW_ERROR);
    test_recovery(14, RELEASE_ERROR);
    test_no_reopen_on_empty();
    test_close_barrier();
    test_video_only_shutdown(17, FLAPPING);
    test_video_only_shutdown(18, OPEN_ERROR);
    test_stop_priority();
    test_inputs();
    test_video_only_shutdown(22, TERMINAL);
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(xiaotai_media_prepare(23, &cfg) == XIAOTAI_MEDIA_IO);
    assert(replay.attempts == 2);

    xiaotai_framework_reset();
    xiaotai_signal_deinit(&g_step_go);
    xiaotai_signal_deinit(&g_step_waiting);
    xiaotai_signal_deinit(&g_sync_done);
    printf("core_media_native_h264: PASS\n");
    return 0;
}
