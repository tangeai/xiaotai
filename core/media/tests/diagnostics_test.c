// SPDX-License-Identifier: MIT
#include "xiaotai/media_control.h"
#include "xiaotai/media_frame.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/port/os.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

static unsigned reads, writes;
static bool fail_write, hold, timeout_only;
static xiaotai_signal_t entered, resume;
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
static xiaotai_err_t record(void *p, void *data, size_t n, size_t *got)
{
    (void)p;
    ++reads;
    if (reads == 2) return XIAOTAI_ERR_TIMEOUT;
    if (reads == (timeout_only ? 53U : 54U)) {
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    xiaotai_delay_ms(1);
    for (size_t i = 0; i < n / 2; i++)
        ((int16_t *)data)[i] = INT16_MIN;
    *got = !timeout_only && reads == 3 ? n - 2 : n;
    return XIAOTAI_OK;
}
static void stats(void *p, xiaotai_audio_stats_t *out)
{
    (void)p;
    out->overruns = reads <= 1 ? UINT32_MAX - 1 : reads < 55 ? 3 : 7;
}
static xiaotai_err_t play(void *p, void *data, size_t n)
{
    (void)p;
    (void)n;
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
    static const xiaotai_audio_input_t m = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16, .roles = {XIAOTAI_CHANNEL_MIC}},
        .info = {.read_timeout_ms = 100, .settle_ms = 20},
        .open = ok,
        .close = ok,
        .read = record,
        .stats = stats};
    return i ? NULL : &m;
}
static const xiaotai_audio_output_t *output(void *p, size_t i)
{
    (void)p;
    static const xiaotai_audio_output_t s = {.desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
                                             .info = {.max_write_frames = 160, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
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
    assert(!xiaotai_media_take(11, XIAOTAI_FRAME_AUDIO, copy));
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
    xiaotai_signal_deinit(&entered);
    xiaotai_signal_deinit(&resume);
}
