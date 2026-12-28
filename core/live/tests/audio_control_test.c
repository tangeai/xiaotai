// SPDX-License-Identifier: MIT
/* Production live adapter + real media pipeline. Only device reads and
 * transport admission are scripted, with one synchronous loan per take. */
#include "xiaotai/board_ops.h"
#include "xiaotai/live_provider.h"
#include "xiaotai/media.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/port/os.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>

static const uint64_t generation = UINT64_C(4294967317);
static atomic_int sample;
static atomic_bool held, borrowed;
static xiaotai_signal_t admitted, release;
static _Thread_local bool control_thread, loan_returned;
static uint64_t revision;

static xiaotai_err_t ok(void *arg)
{
    (void)arg;
    return XIAOTAI_OK;
}

static xiaotai_err_t read_block(void *arg, void *data, size_t bytes, size_t *got)
{
    (void)arg;
    const int value = atomic_exchange(&sample, 0);
    if (!value) {
        xiaotai_delay_ms(1);
        return XIAOTAI_ERR_TIMEOUT;
    }
    for (size_t i = 0; i < bytes / sizeof(int16_t); ++i) ((int16_t *)data)[i] = (int16_t)value;
    *got = bytes;
    return XIAOTAI_OK;
}

static const xiaotai_audio_input_t *input(void *p, size_t index)
{
    (void)p;
    static const xiaotai_audio_input_t mic = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100}, .open = ok, .close = ok, .read = read_block};
    return index ? NULL : &mic;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.audio_input = input};
    return &board;
}

xiaotai_err_t __wrap_xiaotai_cloud_service_rtc_hold_audio(uint64_t g, uint64_t *ticket)
{
    assert(g == generation && !atomic_exchange(&held, true));
    *ticket = ++revision;
    return XIAOTAI_OK;
}

xiaotai_err_t __wrap_xiaotai_cloud_service_rtc_resume_audio(uint64_t g, uint64_t ticket)
{
    assert(g == generation && ticket == revision && atomic_load(&held));
    if (atomic_load(&borrowed)) return XIAOTAI_ERR_BUSY;
    atomic_store(&held, false);
    return XIAOTAI_OK;
}

static void publish(int value)
{
    xiaotai_media_diagnostics_t d;
    assert(!xiaotai_media_get_diagnostics(generation, &d));
    const unsigned before = d.input_samples;
    atomic_store(&sample, value);
    const int64_t deadline = xiaotai_time_us() + 3000000;
    do {
        assert(xiaotai_time_us() < deadline);
        xiaotai_delay_ms(1);
        assert(!xiaotai_media_get_diagnostics(generation, &d));
    } while (d.input_samples == before);
}

static xiaotai_frame_result_t receive(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == generation && f->size == 160);
    assert(f->data[100] == xiaotai_media_alaw_encode_sample(8192));
    return XIAOTAI_FRAME_OK;
}

static xiaotai_frame_result_t loan(uint64_t g, const xiaotai_media_frame_t *f)
{
    assert(g == generation && f->size == 160);
    for (size_t i = 0; i < f->size; ++i) assert(f->data[i] == 0xd5);
    atomic_store(&borrowed, true);
    xiaotai_signal_give(&admitted);
    assert(xiaotai_signal_take(&release, 3000));
    assert(atomic_load(&held));
    atomic_store(&borrowed, false);
    loan_returned = true;
    return XIAOTAI_FRAME_AGAIN;
}

static void *take(void *arg)
{
    (void)arg;
    /* A muted tick carries no measured PCM. Wait for the actual loan,
     * distinguishing an empty lane from the sink returning AGAIN. */
    const int64_t deadline = xiaotai_time_us() + 3000000;
    do {
        assert(xiaotai_time_us() < deadline);
        assert(xiaotai_media_take(generation, XIAOTAI_FRAME_AUDIO, loan) == XIAOTAI_FRAME_AGAIN);
        if (!loan_returned) xiaotai_delay_ms(1);
    } while (!loan_returned);
    return NULL;
}

/* Release the synchronous sink only when the media controller actually
 * waits for it. A no-op mute that returns early will hit BUSY on resume. */
bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    if (ms == XIAOTAI_WAIT_FOREVER && control_thread && atomic_load(&held) && atomic_load(&borrowed))
        xiaotai_signal_give(&release);
    return __real_xiaotai_signal_take(signal, ms);
}

int main(void)
{
    control_thread = true;
    assert(!xiaotai_hal_init());
    assert(!xiaotai_signal_init(&admitted) && !xiaotai_signal_init(&release));
    const xiaotai_live_media_ops_t ops = xiaotai_live_media_ops_production();
    const xiaotai_media_config_t cfg = {.capture = true};
    assert(!ops.prepare_profile(generation, &cfg, XIAOTAI_PLAYBACK_DEFAULT, XIAOTAI_H264_LIVE));
    assert(!ops.start(generation));
    for (unsigned i = 0; i < 3; ++i) {
        assert(!ops.set_capture(generation, true));
        assert(xiaotai_media_take(generation, XIAOTAI_FRAME_AUDIO, receive) == XIAOTAI_FRAME_AGAIN);
        publish(8192);
        assert(!xiaotai_media_take(generation, XIAOTAI_FRAME_AUDIO, receive));
        publish(4096);
        assert(!ops.set_capture(generation, false) && !atomic_load(&held));
        assert(xiaotai_media_take(generation, XIAOTAI_FRAME_AUDIO, receive) == XIAOTAI_FRAME_INACTIVE);
    }
    assert(!ops.set_capture(generation, true));
    assert(!ops.set_inputs(generation, true, XIAOTAI_MEDIA_CAMERA_OFF));
    xiaotai_media_diagnostics_t before, after;
    assert(!xiaotai_media_get_diagnostics(generation, &before));
    atomic_store(&sample, 4096);
    pthread_t reader;
    assert(!pthread_create(&reader, NULL, take, NULL));
    assert(xiaotai_signal_take(&admitted, 3000));
    assert(!ops.set_inputs(generation, true, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!pthread_join(reader, NULL) && !atomic_load(&held));
    assert(!xiaotai_media_get_diagnostics(generation, &after));
    assert(after.input_samples == before.input_samples && !atomic_load(&sample));
    assert(!ops.set_inputs(generation, false, XIAOTAI_MEDIA_CAMERA_OFF));
    publish(8192);
    assert(!xiaotai_media_take(generation, XIAOTAI_FRAME_AUDIO, receive));
    assert(ops.set_inputs(generation, true, XIAOTAI_MEDIA_CAMERA_LIVE) == XIAOTAI_MEDIA_STATE);
    assert(atomic_load(&held) && revision == 6);
    assert(!ops.stop(generation, 0));
    xiaotai_signal_deinit(&release);
    xiaotai_signal_deinit(&admitted);
}
