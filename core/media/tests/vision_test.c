// SPDX-License-Identifier: MIT
/* The camera is simulated. The generation, gates and worker are production
 * code, with no audio, model, board or decoder attached to this fixture. */
#include "xiaotai/framework.h"
#include "xiaotai/media.h"
#include "xiaotai/hal.h"
#include "../sense/local.h"
#include "../stream/canvas.h"
#include "../stream/frame_input.h"
#include "../stream/stream_internal.h"
#include <errno.h>
#include <assert.h>

const xiaotai_audio_input_t *xiaotai_hal_audio_input(size_t i)
{
    (void)i;
    return NULL;
}
const xiaotai_audio_output_t *xiaotai_hal_audio_output(size_t i)
{
    (void)i;
    return NULL;
}
const xiaotai_display_t *xiaotai_hal_display(size_t i)
{
    (void)i;
    return NULL;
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
    (void)d;
    assert(0);
    return XIAOTAI_FAIL;
}
void xt_local_prepare(uint64_t g, const xiaotai_media_config_t *cfg)
{
    (void)g;
    (void)cfg;
}
void xt_local_start(void) {}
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

xiaotai_err_t xiaotai_event_emit(const char *name, const xiaotai_args_t *args, const void *data, size_t size)
{
    (void)args;
    if (!strcmp(name, XIAOTAI_EVENT_MEDIA_OBSERVATION)) {
        xiaotai_media_observation_t event;
        assert(data && size == sizeof(event));
        memcpy(&event, data, sizeof(event));
        assert(event.version == XIAOTAI_MEDIA_OBSERVATION_VERSION && event.bytes == size);
        assert(event.generation && event.sequence && event.sampled_ms && !event.reserved && !event.count);
        assert(!(event.flags & XIAOTAI_MEDIA_OBSERVATION_REGIONS_READY) && !event.spatial && !event.temporal);
        if (event.generation != last_generation) assert(event.sequence == 1);
        else assert(event.sequence > last_sequence);
        last_sequence = event.sequence;
        last_generation = event.generation;
        ++samples;
        if (samples == 1) return XIAOTAI_ERR_NOT_FOUND; /* No subscriber yet. */
    }
    return XIAOTAI_OK;
}
#include "../analyzers/companion/detector.h"
#include "xiaotai/port/os.h"

#include <assert.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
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
    reject_off = false;
    for (unsigned i = 0; i < 1000 && xt_camera_busy(); ++i) xiaotai_delay_ms(2);
    assert(!xt_camera_busy());
}

int main(void)
{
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
    cancel_power_up(last + 3, false);
    assert(!start(last + 5));
    assert(!xiaotai_media_stop(last + 5, 0));
    assert(!loans && opens == closes);
    puts("vision: delayed power cancellation, failed shutdown, owner-only retries and readmission passed");
    puts("vision: 64-bit generation, NV12 loan, gated capture, fallback and preemption passed");
    return 0;
}
