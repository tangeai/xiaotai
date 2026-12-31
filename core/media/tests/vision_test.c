// SPDX-License-Identifier: MIT
/* The camera is simulated. The generation, gates and worker are production
 * code. No real audio, model, board or decoder is used in this fixture. */
#include "xiaotai/framework.h"
#include "xiaotai/media.h"
#include "xiaotai/hal.h"
#include "../sense/local.h"
#include "../stream/canvas.h"
#include "../stream/frame_input.h"
#include "../stream/stream_internal.h"
#include <errno.h>
#include <string.h>
#ifdef XT_PAIRED_MODELS
#include "paired_models.h"
#endif
#include <assert.h>

static unsigned mic_starts, mic_stops;
static xiaotai_err_t start_mic(void *self)
{
    (void)self;
    ++mic_starts;
    return XIAOTAI_OK;
}
static xiaotai_err_t read_mic(void *self, void *data, size_t capacity, size_t *size)
{
    (void)self;
    memset(data, 0, capacity);
    *size = capacity;
    xiaotai_delay_ms(8);
    return XIAOTAI_OK;
}
static xiaotai_err_t stop_mic(void *self)
{
    (void)self;
    ++mic_stops;
    return XIAOTAI_OK;
}
const xiaotai_audio_input_t *xiaotai_hal_audio_input(size_t i)
{
    static const xiaotai_audio_input_t input = {.open = start_mic, .read = read_mic, .close = stop_mic};
    return i ? NULL : &input;
}
const xiaotai_audio_output_t *xiaotai_hal_audio_output(size_t i)
{
    (void)i;
    return NULL;
}
static xiaotai_display_t screen;
const xiaotai_display_t *xiaotai_hal_display(size_t i)
{
    return i ? NULL : &screen;
}

static void screen_sizes(void)
{
    const unsigned sizes[][3] = {{2048, 512, 1}, {512, 2048, 1}, {1024, 1024, 1},
                                 {0, 1080, 0}, {1920, 1080, 0}, {2049, 1, 0},
                                 {1, 2049, 0}, {1024, 1025, 0}, {500, 0, 0}};
    for (unsigned i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
        screen.desc.width = sizes[i][0];
        screen.desc.height = sizes[i][1];
        xiaotai_media_video_capabilities_t caps;
        assert(!xiaotai_media_get_video_capabilities(&caps));
        assert(caps.up_mask && !!caps.down_mask == sizes[i][2] && !!caps.duplex_mask == sizes[i][2]);
        if (!sizes[i][2]) {
            xiaotai_media_config_t cfg = {.down_video = XIAOTAI_VIDEO_MJPEG};
            assert(xiaotai_media_prepare(i + 1U, &cfg) == XIAOTAI_MEDIA_UNSUPPORTED);
        }
    }
}
xiaotai_err_t xiaotai_hal_audio_open_unprocessed(const xiaotai_audio_input_t *p)
{
    (void)p;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
xiaotai_err_t xiaotai_hal_audio_discard(const xiaotai_audio_output_t *p)
{
    (void)p;
    assert(0);
    return XIAOTAI_FAIL;
}
xiaotai_err_t xiaotai_hal_audio_write_timed(const xiaotai_audio_output_t *p, void *d, size_t n, uint32_t ms)
{
    (void)p;
    (void)d;
    (void)n;
    (void)ms;
    assert(0);
    return XIAOTAI_FAIL;
}
xiaotai_err_t xiaotai_hal_audio_read_info(const xiaotai_audio_input_t *p, xiaotai_audio_read_info_t *d)
{
    (void)p;
    *d = (xiaotai_audio_read_info_t){.timestamp_us = xiaotai_time_us()};
    return XIAOTAI_OK;
}
#ifndef XT_PAIRED_MODELS
void xt_local_prepare(uint64_t g, const xiaotai_media_config_t *cfg)
{
    (void)g;
    (void)cfg;
}
void xt_local_start(void) {}
bool xt_local_scoring(uint64_t g)
{
    (void)g;
    return false;
}
bool xt_local_enabled(uint64_t g)
{
    (void)g;
    return false;
}
void xt_listener_observe(const xt_pcm_observation_t *o)
{
    (void)o;
    assert(0);
}
xiaotai_media_status_t xt_sense_stop(uint32_t ms)
{
    (void)ms;
    return XIAOTAI_MEDIA_OK;
}
#endif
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
int xt_ingest_jpeg(uint64_t g, uint32_t t, const void *d, size_t n)
{
    (void)g;
    (void)t;
    (void)d;
    (void)n;
    return -EINVAL;
}
#include <stdatomic.h>
#include <string.h>
static _Atomic uint64_t last_generation, last_sequence;
static atomic_uint samples;
#ifdef XT_PAIRED_MODELS
static atomic_bool saw_region;
#endif

xiaotai_err_t xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)args;
    if (!strcmp(name, XIAOTAI_EVENT_MEDIA_OBSERVATION)) {
        xiaotai_media_observation_t event;
        assert(data && size == sizeof(event));
        memcpy(&event, data, sizeof(event));
        assert(event.version == XIAOTAI_MEDIA_OBSERVATION_VERSION && event.bytes == size);
        assert(event.generation && event.sequence && event.sampled_ms && !event.reserved);
        bool regions = false;
#ifdef XT_PAIRED_MODELS
        regions = pair_active(TEST_IMAGE);
        if (regions && pair_runs(TEST_IMAGE) > 1) {
            assert(event.count == 1);
            const xiaotai_media_region_t *r = event.regions;
            assert(r->y0 > .43958f && r->y0 < .43959f);
            assert(r->y1 > .62708f && r->y1 < .62709f);
            saw_region = true;
        } else
#endif
        {
            assert(!event.count);
        }
        assert(!!(event.flags & XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY) == regions);
        assert(!event.spatial && !event.temporal);
        if (event.generation != last_generation) assert(event.sequence == 1);
        else assert(event.sequence > last_sequence);
        last_sequence = event.sequence;
        last_generation = event.generation;
        ++samples;
        if (samples == 1) return XIAOTAI_ERR_NOT_FOUND; /* No subscriber yet. */
    }
    return XIAOTAI_OK;
}
#include "detector.h"
#include "xiaotai/port/os.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
static atomic_uint opens, loans, closes;
static atomic_bool fail, delayed, pause_on_restart, powering, reject_off, force_reopen, encoding;
static atomic_uint off_failures;
static xiaotai_task_t owner;
static atomic_uint returns, detector_calls, probes;
static int64_t available_at;
int __real_xt_detector_open(xt_detector_t **model);
int __wrap_xt_detector_open(xt_detector_t **model)
{
    /* A backend can acquire its physical camera at first borrow. A detector
     * must not compete with its previous owner or hold a borrowed buffer. */
    assert(returns > detector_calls && !loans && opens == closes + 1);
    ++detector_calls;
    return __real_xt_detector_open(model);
}
static uint8_t buffer[640 * 480 * 3 / 2];
static xiaotai_err_t power(void *self, bool on)
{
    (void)self;
    if (on) {
        assert(!xiaotai_task_borrow_current(&owner));
        if (atomic_exchange(&pause_on_restart, false)) {
            powering = true;
            /* Wait until the control task has requested OFF and is waiting
             * for acknowledgement before returning from set_power(true). */
            for (int i = 0;; ++i) {
                media_session_t *active;
                assert(!xt_stream_lock(&active) && active);
                unsigned gate = atomic_load(&active->stream->video_gate);
                media_unlock();
                if (!(gate & (SEND | OBSERVE))) break;
                assert(i < 3000);
                xiaotai_delay_ms(1);
            }
            reject_off = true;
        }
    } else {
        assert(xiaotai_task_is_current(&owner));
        if (reject_off) {
            ++off_failures;
            return XIAOTAI_FAIL;
        }
    }
    return 0;
}
static xiaotai_err_t open_camera(void *self, const xiaotai_camera_mode_t *mode)
{
    (void)self;
    encoding = mode->format == XIAOTAI_CAMERA_H264;
    if (encoding) assert(mode->width == 1280 && mode->height == 720);
    else assert(mode->format == XIAOTAI_CAMERA_NV12 && mode->width == 640 && mode->height == 480);
    assert(opens == closes && !loans);
    if (fail) return XIAOTAI_ERR_INVALID_STATE;
    available_at = xiaotai_time_us() + (delayed ? 2700000 : 0);
    ++opens;
    return 0;
}
static xiaotai_err_t borrow(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    assert(!loans && opens == closes + 1);
    ++probes;
    if (encoding) return XIAOTAI_ERR_NOT_FOUND;
    if (atomic_exchange(&force_reopen, false)) return XIAOTAI_FAIL;
    if (xiaotai_time_us() < available_at) return XIAOTAI_ERR_NOT_FOUND;
    *frame = (xiaotai_camera_frame_t){.data = buffer,
                                      .width = 640,
                                      .height = 480,
                                      .rows = 480,
                                      .format = XIAOTAI_CAMERA_NV12,
                                      .size = sizeof(buffer)};
    ++loans;
    return 0;
}
static xiaotai_err_t give(void *self, xiaotai_camera_frame_t *frame)
{
    (void)self;
    assert(loans == 1 && frame->data == buffer);
    --loans;
    ++returns;
    return 0;
}
static xiaotai_err_t close_camera(void *self)
{
    (void)self;
    assert(!loans && opens == closes + 1);
    ++closes;
    return 0;
}
const xiaotai_camera_t *xiaotai_hal_camera(size_t index)
{
    static const xiaotai_camera_t camera = {.desc = {.formats = XIAOTAI_CAMERA_NV12 | XIAOTAI_CAMERA_H264,
                                                     .flags = XIAOTAI_CAMERA_OUTPUT_1280X720,
                                                     .max_width = 1280,
                                                     .max_height = 720,
                                                     .max_fps = 15},
                                            .set_power = power,
                                            .open = open_camera,
                                            .borrow = borrow,
                                            .release = give,
                                            .close = close_camera};
    return index ? NULL : &camera;
}
static xiaotai_media_status_t start(uint64_t g)
{
    xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(!xiaotai_media_prepare_profile(g, &cfg, 0, XIAOTAI_H264_HD_WIDE));
    assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OBSERVE));
    return xiaotai_media_start(g);
}

static xiaotai_frame_result_t reject_frame(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    (void)f;
    assert(!"observation must not publish a frame");
    return XIAOTAI_FRAME_FAILED;
}

static uint64_t wait_for(uint64_t g, uint64_t after)
{
    int64_t end = xiaotai_time_us() + 6000000;
    while (last_generation != g || last_sequence <= after) {
        assert(xiaotai_time_us() < end);
        xiaotai_delay_ms(10);
    }
    assert(xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, reject_frame) == XIAOTAI_FRAME_INACTIVE);
    return last_sequence;
}

static void cancel_power_up(uint64_t g, bool local)
{
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    powering = false;
    off_failures = 0;
    assert(!xiaotai_media_prepare_profile(g, &cfg, 0, XIAOTAI_H264_HD_WIDE));
    if (local) assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OBSERVE));
    assert(!xiaotai_media_start(g));
    pause_on_restart = true;
    force_reopen = local;
    for (unsigned i = 0; i < 2000 && !powering; ++i) xiaotai_delay_ms(2);
    assert(powering);
    assert(xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
    assert(!loans && opens == closes && off_failures >= 2 && xt_camera_busy());
    assert(xiaotai_media_prepare_profile(g + 1, &cfg, 0, XIAOTAI_H264_HD_WIDE) == XIAOTAI_MEDIA_BUSY);
    const unsigned before = opens, previous = mic_starts;
    xiaotai_media_config_t mic = {.capture = true, .transmit = !local};
    assert(!xiaotai_media_prepare(g + 2, &mic));
    assert(!xiaotai_media_start(g + 2));
    assert(!xiaotai_media_stop(g + 2, 0));
    assert(mic_starts == previous + 1 && mic_starts == mic_stops);
    assert(opens == before && xt_camera_busy());
    reject_off = false;
    for (unsigned i = 0; i < 1000 && xt_camera_busy(); ++i) xiaotai_delay_ms(2);
    assert(!xt_camera_busy());
}

#ifdef XT_PAIRED_MODELS
static void pair_analysis(uint64_t g)
{
    const xiaotai_media_config_t cfg = {.capture = true};
    const xiaotai_media_local_options_t scores = {
        .version = XIAOTAI_MEDIA_LOCAL_VERSION, .bytes = sizeof(scores),
        .flags = XIAOTAI_MEDIA_LOCAL_SCORES, .threshold_ppm = 850000};
    /* A private reservation survives a failed HAL open with *out == NULL.
     * Four consecutive close failures exercise both worker retry loops. */
    pair_begin(TEST_AUDIO);
    assert(!xiaotai_media_prepare(g, &cfg));
    assert(xiaotai_media_enable_local(g, &scores) == XIAOTAI_MEDIA_IO);
    assert(!xiaotai_media_stop(g, 0));
    assert(pair_retries(TEST_AUDIO) == 4 && pair_closes(TEST_AUDIO) == 1);

    pair_begin(TEST_IMAGE);
    ++g;
    assert(!xiaotai_media_prepare(g, &cfg));
    assert(!xiaotai_media_enable_local(g, &scores));
    assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OBSERVE));
    assert(!xiaotai_media_start(g));
    for (unsigned i = 0; !pair_closes(TEST_IMAGE); ++i) {
        assert(i < 2500);
        xiaotai_delay_ms(2);
    }
    assert(xiaotai_media_stop(g, 0) == XIAOTAI_MEDIA_IO);
    assert(pair_retries(TEST_IMAGE) == 4 && pair_closes(TEST_IMAGE) == 1);
    assert(pair_closes(TEST_AUDIO) == 2 && !loans && opens == closes);

    /* A later generation on fresh tasks must acquire both exact slots.
     * Turning the image path off must not retire audio. */
    pair_begin(TEST_VALID);
    ++g;
    unsigned audio_runs = pair_runs(TEST_AUDIO);
    assert(!xiaotai_media_prepare(g, &cfg));
    assert(!xiaotai_media_enable_local(g, &scores));
    assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OBSERVE));
    assert(!xiaotai_media_start(g));
    (void)wait_for(g, 0);
    for (unsigned i = 0; !saw_region || audio_runs == pair_runs(TEST_AUDIO); ++i) {
        assert(i < 2500);
        xiaotai_delay_ms(2);
    }
    assert(pair_runs(TEST_IMAGE) && pair_active(TEST_AUDIO) && pair_active(TEST_IMAGE));
    assert(!xiaotai_media_set_inputs(g, false, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(pair_active(TEST_AUDIO) && !pair_active(TEST_IMAGE));
    assert(!xiaotai_media_stop(g, 0));
    assert(!pair_active(TEST_AUDIO) && !pair_active(TEST_IMAGE));
    assert(pair_closes(TEST_AUDIO) == 3 && pair_closes(TEST_IMAGE) == 2);
    puts("vision: paired inference, hidden rollback retries, original-task close and recovery passed");
}
#endif

int main(void)
{
    screen_sizes();
    memset(buffer, 128, sizeof(buffer));
    assert(xiaotai_media_set_inputs(0, false, XIAOTAI_MEDIA_CAMERA_OFF) == XIAOTAI_MEDIA_INVALID);
    assert(!start(20));
    assert(wait_for(20, 0) >= 1);
    assert(xiaotai_media_stop(19, 0) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_stop(20, 0));
    assert(opens == 1 && closes == 1 && !loans && detector_calls == 1);
    delayed = true;
    assert(!start(22));
    assert(last_generation == 20 && last_sequence);
    assert(wait_for(22, 0) >= 1 && opens == 2 && detector_calls == 2);
    assert(!xiaotai_media_stop(22, 0));
    assert(opens == closes && !loans);
    unsigned seen = probes;
    assert(!start(23));
    for (unsigned i = 0; i < 200 && probes == seen; ++i) xiaotai_delay_ms(5);
    assert(probes > seen);
    assert(!xiaotai_media_stop(23, 0));
    assert(opens == 3 && closes == 3 && !loans && detector_calls == 2);
    delayed = false;
    puts("vision: delayed first frame, model after release and cancellation before allocation passed");
    fail = true;
    assert(start(24) != XIAOTAI_MEDIA_OK);
    assert(last_generation == 22);
    assert(!xiaotai_media_stop(24, 0) && opens == closes && !loans);
    fail = false;
    uint64_t last = UINT64_C(0x100000019);
    assert(!start(last));
    (void)wait_for(last, 0);
    assert(last_generation == last);
    assert(xiaotai_media_set_inputs(last, false, XIAOTAI_MEDIA_CAMERA_LIVE) == XIAOTAI_MEDIA_STATE);
    assert(xiaotai_media_set_inputs(last, false, XIAOTAI_MEDIA_CAMERA_BLACK) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_set_inputs(last, false, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(opens == closes && !loans);
    uint64_t seq = last_sequence;
    unsigned held = samples;
    xiaotai_delay_ms(305);
    assert(last_sequence == seq && samples == held);
    assert(xiaotai_media_take(last, XIAOTAI_FRAME_VIDEO, reject_frame) == XIAOTAI_FRAME_INACTIVE);
    assert(!xiaotai_media_set_inputs(last, false, XIAOTAI_MEDIA_CAMERA_OBSERVE));
    assert(wait_for(last, seq) > seq);
    assert(!xiaotai_media_stop(last, 0));
    assert(opens == closes && !loans);
    cancel_power_up(last + 1, true);
    cancel_power_up(last + 4, false);
    assert(!start(last + 7));
    assert(!xiaotai_media_stop(last + 7, 0));
#ifdef XT_PAIRED_MODELS
    pair_analysis(last + 8);
#endif
    assert(!loans && opens == closes);
    puts("vision: delayed power cancellation, failed shutdown, owner-only retries and readmission passed");
    puts("vision: 64-bit generation, NV12 loan, gated capture, fallback and preemption passed");
    return 0;
}
