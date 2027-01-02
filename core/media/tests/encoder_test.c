// SPDX-License-Identifier: MIT
#include "camera_fixture.h"
#include "video_test_check.h"
#include "../src/encoder.h"
#include <pthread.h>
#include <stdatomic.h>

static const uint8_t key[] = {0, 0, 0, 1, 0x67, 1, 0, 0, 1, 0x68, 1, 0, 0, 1, 0x65, 9};
static const uint8_t delta[] = {0, 0, 1, 0x41, 7};
static unsigned loans, releases, opens, closes, attempts;
enum { LATE_FRAME = 19, LOAD_FRAME = LATE_FRAME + 1005, PACED_FRAMES = LOAD_FRAME + 8 };
static int64_t stamps[PACED_FRAMES];
static unsigned pictures;

static void slow_return(void)
{
    /* The transport and camera loan can outlast the post-encode gap. */
    if (pictures == LOAD_FRAME + 1 || pictures == LOAD_FRAME + 2) xiaotai_delay_ms(25);
}

static void late_camera(void)
{
    /* Miss two live deadlines while waiting for a camera buffer. */
    if (pictures == 16) xiaotai_delay_ms(178);
    /* Three periods later, miss the exact 250 ms boundary by 20 ms. */
    if (pictures == LATE_FRAME) xiaotai_delay_ms(20);
}

static bool fail_init = true, stop_in_encode;
static atomic_bool fail_enc_release;
static atomic_uint release_hold_at, release_seen;
static xiaotai_signal_t entered, resume, delta_ready, allow_delta;

static bool throttle_mode;
static const int64_t *throttle_script;
static size_t throttle_script_len;
static size_t throttle_script_pos;
static atomic_bool throttle_script_done;
static int64_t throttle_encoded_us[64];
static bool throttle_encoded_key[64];
static size_t throttle_encoded_count;
static uint32_t throttle_delivered_ms[64];
static bool throttle_delivered_key[64];
static size_t throttle_delivered_count;
static uint64_t throttle_req_key_gen;
static size_t throttle_req_key_at;

static xiaotai_err_t throttle_fill(xiaotai_camera_frame_t *frame)
{
    if (throttle_script_pos >= throttle_script_len) {
        atomic_store(&throttle_script_done, true);
        return XIAOTAI_ERR_NOT_FOUND;
    }
    const size_t idx = throttle_script_pos++;
    if (throttle_req_key_gen != 0U && idx == throttle_req_key_at) {
        CHECK(xiaotai_media_request_key(throttle_req_key_gen) == XIAOTAI_MEDIA_OK);
    }
    frame->captured_us = throttle_script[idx];
    return XIAOTAI_OK;
}

static xiaotai_frame_result_t throttle_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    assert(f->format == XIAOTAI_FRAME_H264);
    CHECK(throttle_delivered_count < sizeof(throttle_delivered_ms) / sizeof(throttle_delivered_ms[0]));
    throttle_delivered_ms[throttle_delivered_count] = f->timestamp_ms;
    throttle_delivered_key[throttle_delivered_count] = f->key;
    ++throttle_delivered_count;
    return XIAOTAI_FRAME_OK;
}

static void run_throttle_case(uint64_t gen, const int64_t *stamps_us, size_t count)
{
    throttle_mode = true;
    throttle_script = stamps_us;
    throttle_script_len = count;
    throttle_script_pos = 0;
    atomic_store(&throttle_script_done, false);
    throttle_encoded_count = 0;
    throttle_delivered_count = 0;
    on_camera_fill = throttle_fill;
    camera_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV422, .max_width = 320, .max_height = 240, .max_fps = 45,
    };
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    CHECK(!xiaotai_media_prepare(gen, &cfg) && !xiaotai_media_start(gen));
    const int64_t deadline = xiaotai_time_us() + 3000000LL;
    while (!atomic_load(&throttle_script_done)) {
        CHECK(xiaotai_time_us() < deadline);
        (void)xiaotai_media_take(gen, XIAOTAI_FRAME_VIDEO, throttle_sink);
        xiaotai_delay_ms(1);
    }
    while (xiaotai_media_take(gen, XIAOTAI_FRAME_VIDEO, throttle_sink) == XIAOTAI_FRAME_OK) {}
    xiaotai_media_diagnostics_t d = {0};
    CHECK(!xiaotai_media_get_diagnostics(gen, &d));
    CHECK(d.raw_frames == count && d.video_drops == 0U);
    CHECK(xiaotai_media_stop(gen, 0) == XIAOTAI_MEDIA_OK);
    CHECK(borrowed == returned && loans == releases && opens == closes);
    CHECK(throttle_encoded_count == throttle_delivered_count);
    on_camera_fill = NULL;
    throttle_mode = false;
}
struct media_encoder {
    unsigned count;
};
static media_encoder_t codec;

static xiaotai_err_t init(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc,
                          xiaotai_h264_profile_t profile, media_encoder_t **out)
{
    assert(profile == XIAOTAI_H264_LIVE);
    assert(desc && (mode->format == XIAOTAI_CAMERA_YUV422 || mode->format == XIAOTAI_CAMERA_YUV420_PAIRED));
    if (fail_init) return XIAOTAI_ERR_NO_MEM;
    ++opens;
    *out = &codec;
    return XIAOTAI_OK;
}
static xiaotai_err_t encode(media_encoder_t *e, const xiaotai_camera_frame_t *raw, bool force,
                            xiaotai_media_frame_t *f)
{
    assert(e == &codec && (raw->format == XIAOTAI_CAMERA_YUV422 || raw->format == XIAOTAI_CAMERA_YUV420_PAIRED) &&
           loans == releases);
    if (throttle_mode) {
        CHECK(throttle_encoded_count < sizeof(throttle_encoded_us) / sizeof(throttle_encoded_us[0]));
        throttle_encoded_us[throttle_encoded_count] = raw->captured_us;
        throttle_encoded_key[throttle_encoded_count] = force;
        ++throttle_encoded_count;
        ++loans;
        *f = (xiaotai_media_frame_t){
            .format = XIAOTAI_FRAME_H264,
            .data = force ? key : delta,
            .size = force ? sizeof key : sizeof delta,
            .timestamp_ms = (uint32_t)(raw->captured_us / 1000LL),
            .key = force,
        };
        return XIAOTAI_OK;
    }
    if (camera_desc.formats) {
        if (pictures < (raw->format == XIAOTAI_CAMERA_YUV422 ? PACED_FRAMES : 2U)) {
            stamps[pictures++] = xiaotai_time_us();
            if (pictures > LOAD_FRAME && pictures <= LOAD_FRAME + 3) xiaotai_delay_ms(65);
            if (pictures == LOAD_FRAME + 5 || pictures == LOAD_FRAME + 6) xiaotai_delay_ms(45);
            /* Overrun one 12 fps period on the controlled capture clock. */
            if (pictures == 13 && raw->format == XIAOTAI_CAMERA_YUV422) xiaotai_delay_ms(100);
        }
        ++loans;
        *f = (xiaotai_media_frame_t){XIAOTAI_FRAME_MJPEG, jpeg, sizeof jpeg, 42, true};
        return XIAOTAI_OK;
    }
    if (stop_in_encode) {
        assert(force);
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
    }
    ++attempts;
    if (attempts == 5) {
        xiaotai_signal_give(&delta_ready);
        assert(xiaotai_signal_take(&allow_delta, 3000));
    }
    if (attempts == 1) return XIAOTAI_ERR_BUSY;
    ++loans;
    *f = (xiaotai_media_frame_t){XIAOTAI_FRAME_H264, force ? key : delta, force ? sizeof key : sizeof delta, 42,
                                 force};
    if (attempts == 2) {
        assert(force);
        f->data = delta;
        f->size = sizeof delta;
    }
    return XIAOTAI_OK;
}
static xiaotai_err_t release(media_encoder_t *e, const xiaotai_media_frame_t *f)
{
    assert(e == &codec && f->data && loans == releases + 1);
    ++releases;
    return atomic_exchange(&fail_enc_release, false) ? XIAOTAI_FAIL : XIAOTAI_OK;
}
static xiaotai_err_t destroy(media_encoder_t *e)
{
    assert(e == &codec && loans == releases);
    ++closes;
    return XIAOTAI_OK;
}
static xiaotai_err_t query_codec(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc)
{
    assert(mode && desc);
    return XIAOTAI_OK;
}

const media_encoder_ops_t *media_encoder_for(xiaotai_video_mode_t v)
{
    static const media_encoder_ops_t h264_ops = {XIAOTAI_CAMERA_YUV422, query_codec, init, encode, release, destroy};
    static const media_encoder_ops_t mjpeg_ops = {
        XIAOTAI_CAMERA_YUV422 | XIAOTAI_CAMERA_YUV420_PAIRED, query_codec, init, encode, release, destroy};
    if (v == XIAOTAI_VIDEO_H264) return &h264_ops;
    if (v == XIAOTAI_VIDEO_MJPEG) return &mjpeg_ops;
    return NULL;
}

static unsigned calls;
static xiaotai_frame_result_t sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    if (g == 4 || g == 9) {
        assert(f->format == XIAOTAI_FRAME_MJPEG);
        return XIAOTAI_FRAME_OK;
    }
    assert(g == 2 && f->format == XIAOTAI_FRAME_H264 && f->timestamp_ms == 42);
    assert(loans == releases + 1 && borrowed == returned + 1);
    ++calls;
    assert(f->key == (calls != 3));
    assert(f->data == (f->key ? key : delta));
    if (calls == 1) return XIAOTAI_FRAME_FAILED;
    if (calls == 4) {
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
        assert(f->data == key && loans == releases + 1 && borrowed == returned + 1);
    }
    return XIAOTAI_FRAME_OK;
}
static void *poller(void *arg)
{
    (void)arg;
    assert(!poll_video(2, sink));
    return NULL;
}
static void *stopper(void *arg)
{
    if (arg) {
        assert(!xiaotai_media_stop(3, 0));
        return NULL;
    }
    /* The injected malformed key is a runtime fault. */
    assert(xiaotai_media_stop(2, 0) == XIAOTAI_MEDIA_IO);
    return NULL;
}
static void hold_throttled_release(void)
{
    unsigned n = atomic_fetch_add(&release_seen, 1) + 1;
    if (n == atomic_load(&release_hold_at)) {
        xiaotai_signal_give(&entered);
        assert(xiaotai_signal_take(&resume, 3000));
    }
}

typedef struct {
    uint64_t g;
    xiaotai_media_status_t status;
} off_call_t;

static void *call_camera_off(void *arg)
{
    off_call_t *call = arg;
    call->status = xiaotai_media_set_inputs(call->g, false, XIAOTAI_MEDIA_CAMERA_OFF);
    return NULL;
}

static xiaotai_frame_result_t hold_enc_sink(uint64_t g, const xiaotai_media_frame_t *f)
{
    (void)g;
    assert(f->format == XIAOTAI_FRAME_H264);
    xiaotai_signal_give(&entered);
    assert(xiaotai_signal_take(&resume, 3000));
    return XIAOTAI_FRAME_OK;
}

static void *poll_hold_enc(void *arg)
{
    uint64_t g = *(uint64_t *)arg;
    assert(!poll_video(g, hold_enc_sink));
    return NULL;
}

static void test_teardown_release_fail_closed(void)
{
    /* P1-1: throttled c->release() fails while concurrent set_inputs(OFF) runs. */
    const int64_t throttled_seq[2] = {4000000LL, 4010000LL};
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    throttle_mode = true;
    throttle_script = throttled_seq;
    throttle_script_len = 2;
    throttle_script_pos = 0;
    atomic_store(&throttle_script_done, false);
    throttle_encoded_count = throttle_delivered_count = 0;
    atomic_store(&release_seen, 0);
    atomic_store(&release_hold_at, 2);
    atomic_store(&fail_release, false);
    atomic_store(&fail_enc_release, false);
    on_camera_fill = throttle_fill;
    on_camera_release = hold_throttled_release;
    camera_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV422, .max_width = 320, .max_height = 240, .max_fps = 45,
    };
    assert(!xiaotai_media_prepare(11, &cfg) && !xiaotai_media_start(11));
    assert(!poll_video(11, throttle_sink));
    assert(xiaotai_signal_take(&entered, 3000));
    off_call_t off = {.g = 11};
    pthread_t ctrl;
    assert(!pthread_create(&ctrl, NULL, call_camera_off, &off));
    int64_t deadline = xiaotai_time_us() + 3000000;
    while (xiaotai_media_take(11, XIAOTAI_FRAME_VIDEO, throttle_sink) != XIAOTAI_FRAME_INACTIVE)
        assert(xiaotai_time_us() < deadline);
    atomic_store(&fail_release, true);
    xiaotai_signal_give(&resume);
    assert(!pthread_join(ctrl, NULL));
    atomic_store(&fail_release, false);
    assert(off.status == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_set_inputs(11, false, XIAOTAI_MEDIA_CAMERA_LIVE) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_stop(11, 0) == XIAOTAI_MEDIA_IO);
    on_camera_fill = NULL;
    on_camera_release = NULL;
    atomic_store(&release_hold_at, 0);
    assert(!powered && opened == closed && borrowed == returned && opens == closes && loans == releases);

    /* P1-2: encoder s->ops->release() fails while set_inputs(OFF) drains the last frame. */
    const int64_t spaced_seq[2] = {5000000LL, 5100000LL};
    throttle_script = spaced_seq;
    throttle_script_len = 2;
    throttle_script_pos = 0;
    atomic_store(&throttle_script_done, false);
    throttle_encoded_count = throttle_delivered_count = 0;
    on_camera_fill = throttle_fill;
    assert(!xiaotai_media_prepare(12, &cfg) && !xiaotai_media_start(12));
    uint64_t g12 = 12;
    pthread_t reader;
    assert(!pthread_create(&reader, NULL, poll_hold_enc, &g12));
    assert(xiaotai_signal_take(&entered, 3000));
    off = (off_call_t){.g = 12};
    assert(!pthread_create(&ctrl, NULL, call_camera_off, &off));
    deadline = xiaotai_time_us() + 3000000;
    while (xiaotai_media_take(12, XIAOTAI_FRAME_VIDEO, throttle_sink) != XIAOTAI_FRAME_INACTIVE)
        assert(xiaotai_time_us() < deadline);
    atomic_store(&fail_enc_release, true);
    xiaotai_signal_give(&resume);
    assert(!pthread_join(ctrl, NULL) && !pthread_join(reader, NULL));
    assert(off.status == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_set_inputs(12, false, XIAOTAI_MEDIA_CAMERA_LIVE) == XIAOTAI_MEDIA_IO);
    assert(xiaotai_media_stop(12, 0) == XIAOTAI_MEDIA_IO);
    on_camera_fill = NULL;
    throttle_mode = false;
    assert(!powered && opened == closed && borrowed == returned && opens == closes && loans == releases);
}

int main(void)
{
    assert(!xiaotai_hal_init());
    assert(!xiaotai_signal_init(&delta_ready) && !xiaotai_signal_init(&allow_delta));
    assert(!xiaotai_signal_init(&entered) && !xiaotai_signal_init(&resume));
    xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_H264};
    assert(xiaotai_media_prepare(1, &cfg) == XIAOTAI_MEDIA_NO_MEMORY);
    fail_init = false;
    assert(xiaotai_media_prepare(1, &cfg) == XIAOTAI_MEDIA_STATE);
    assert(!xiaotai_media_prepare(2, &cfg) && !xiaotai_media_enable_loopback(2, false, true) &&
           !xiaotai_media_start(2));
    assert(poll_video(2, sink) == XIAOTAI_FRAME_FAILED);
    assert(!poll_video(2, sink));
    assert(xiaotai_signal_take(&delta_ready, 3000));
    assert(!xiaotai_media_request_key(2) && !xiaotai_media_request_key(2));
    xiaotai_signal_give(&allow_delta);
    assert(!poll_video(2, sink));
    xiaotai_media_frame_t f = {XIAOTAI_FRAME_H264, key + 10, sizeof key - 10, 0, true};
    assert(xiaotai_media_submit(2, &f) == XIAOTAI_FRAME_INVALID);
    f.data = key;
    f.size = sizeof key;
    assert(!xiaotai_media_submit(2, &f));
    pthread_t reader, stop;
    assert(!pthread_create(&reader, NULL, poller, NULL));
    assert(xiaotai_signal_take(&entered, 3000));
    assert(!pthread_create(&stop, NULL, stopper, NULL));
    int64_t end = xiaotai_time_us() + 3000000;
    while (xiaotai_media_take(2, XIAOTAI_FRAME_VIDEO, sink) != XIAOTAI_FRAME_INACTIVE)
        assert(xiaotai_time_us() < end);
    xiaotai_signal_give(&resume);
    assert(!pthread_join(reader, NULL) && !pthread_join(stop, NULL));
    assert(!powered && opened == closed && borrowed == returned && opens == closes && loans == releases);
    stop_in_encode = true;
    assert(!xiaotai_media_prepare(3, &cfg) && !xiaotai_media_start(3));
    assert(xiaotai_signal_take(&entered, 3000));
    assert(!pthread_create(&stop, NULL, stopper, &cfg));
    end = xiaotai_time_us() + 3000000;
    while (xiaotai_media_take(3, XIAOTAI_FRAME_VIDEO, sink) != XIAOTAI_FRAME_INACTIVE)
        assert(xiaotai_time_us() < end);
    assert(borrowed == returned + 1 && opens == closes + 1);
    xiaotai_signal_give(&resume);
    assert(!pthread_join(stop, NULL));
    assert(!powered && opened == closed && borrowed == returned && opens == closes && loans == releases);
    camera_desc = (xiaotai_camera_desc_t){.formats = XIAOTAI_CAMERA_YUV422, .max_width = 320, .max_height = 240};
    cfg = (xiaotai_media_config_t){.video = XIAOTAI_VIDEO_MJPEG, .decode_audio = true};
    use_camera_clock = true;
    on_camera_borrow = late_camera;
    on_camera_release = slow_return;
    assert(!xiaotai_media_prepare(4, &cfg) && !xiaotai_media_start(4));
    for (unsigned i = 0; i < PACED_FRAMES; ++i) assert(!poll_video(4, sink));
    assert(!xiaotai_media_stop(4, 0));
    on_camera_borrow = NULL;
    on_camera_release = NULL;
    use_camera_clock = false;
    assert(pictures == PACED_FRAMES);
#if defined(XIAOTAI_MJPEG_VIEW_FPS) && XIAOTAI_MJPEG_VIEW_FPS == 12
    for (unsigned i = 1; i <= 12; ++i)
        assert(stamps[i] - stamps[0] == ((i * 1000 + 11) / 12) * 1000);
    assert(stamps[13] - stamps[12] == 100000 + 8000);
    assert(stamps[14] - stamps[13] == 84000);
    assert(stamps[16] - stamps[13] == 250000 + 178000);
    assert(stamps[17] - stamps[16] == 84000);
    assert(stamps[LATE_FRAME] - stamps[16] == 250000 + 20000);
    /* Rebase instead of shortening the next interval to 64 ms. */
    assert(stamps[LATE_FRAME + 1] - stamps[LATE_FRAME] == 84000);
    /* At 1003 intervals truncation rounds to 83583 ms instead of 83584.
     * At 1004 both round to 83667 ms, so check both sides of the drift. */
    assert(stamps[LATE_FRAME + 1003] - stamps[LATE_FRAME] == 83584000);
    assert(stamps[LATE_FRAME + 1004] - stamps[LATE_FRAME] == 83667000);
    /* Two expensive encodes must leave headroom after both loans are
     * returned. A fast frame immediately restores the live cadence. */
    assert(stamps[LOAD_FRAME + 1] - stamps[LOAD_FRAME] == 90000 + 8000);
    assert(stamps[LOAD_FRAME + 2] - stamps[LOAD_FRAME + 1] == 90000 + 24000);
    assert(stamps[LOAD_FRAME + 3] - stamps[LOAD_FRAME + 2] == 65000 + 24000);
    assert(stamps[LOAD_FRAME + 4] - stamps[LOAD_FRAME + 3] == 84000);
    /* Two 45 ms encodes qualify as heavy, but the normal deadline is later. */
    assert(stamps[LOAD_FRAME + 6] - stamps[LOAD_FRAME + 4] == 166000);
#else
    for (unsigned i = 1; i < PACED_FRAMES; ++i) {
        if (i == LOAD_FRAME + 2 || i == LOAD_FRAME + 3) {
            /* Consecutive heavy encodes at 8 fps must also reserve half a period
             * after both loans return instead of starving UI/touch on Core 1. */
            assert(stamps[i] - stamps[i - 1] == (i == LOAD_FRAME + 2 ? 90000 : 65000) + 63000);
        } else {
            assert(stamps[i] - stamps[i - 1] == 125000 + (i == 16 ? 178000 : i == LATE_FRAME ? 20000 : 0));
        }
    }
#endif
    assert(borrowed == returned && loans == releases);

    /* Issue #160 P1-1: chip-neutral timestamp-based H.264 frame-rate throttling. */
    /* Four admissions every nine ticks. Three two-tick gaps consume
     * the advance, then the fourth interval must span three ticks. */
    int64_t fps45[90];
    for (size_t i = 0; i < 90; ++i) fps45[i] = 1000000LL + (int64_t)i * 1000000 / 45;
    stop_in_encode = false;
    run_throttle_case(5, fps45, 90);
    fprintf(stderr, "LIVE 45 Hz: %zu frames in 2 s\n", throttle_encoded_count);
    CHECK(throttle_encoded_count == 40 && throttle_delivered_count == 40);
    for (size_t i = 0; i < throttle_encoded_count; ++i) {
        CHECK(throttle_encoded_us[i] == fps45[9 * (i / 4) + 2 * (i % 4)]);
        CHECK(throttle_delivered_ms[i] == throttle_encoded_us[i] / 1000);
    }

    /* 2. 10 fps low-rate stream (10 frames, 100000 us apart) -> 0 frames dropped by throttle. */
    int64_t fps10[10];
    for (size_t i = 0; i < 10; ++i) fps10[i] = 2000000LL + (int64_t)i * 100000LL;
    run_throttle_case(6, fps10, 10);
    CHECK(throttle_encoded_count == 10);
    for (size_t i = 0; i < 10; ++i) CHECK(throttle_encoded_us[i] == fps10[i]);

    /* 3. Monotonic clock wrap-around / backward jump -> admits immediately and resumes pacing. */
    const int64_t wrap_seq[5] = {5000000LL, 5022222LL, 100000LL, 122222LL, 166666LL};
    run_throttle_case(7, wrap_seq, 5);
    assert(throttle_encoded_count == 3);
    assert(throttle_encoded_us[0] == 5000000LL);
    assert(throttle_encoded_us[1] == 100000LL);
    assert(throttle_encoded_us[2] == 166666LL);

    /* A skipped key request survives until the next two-tick admission.
     * A long stall earns no credit for a duplicate or a one-tick burst. */
    const int64_t key_seq[] = {
        3000000, 3022222, 3044444, 3066666, 3088888, 3500000, 3500000, 3522222, 3544444,
    };
    throttle_req_key_gen = 8U;
    throttle_req_key_at = 1U;
    run_throttle_case(8, key_seq, sizeof key_seq / sizeof *key_seq);
    throttle_req_key_gen = 0U;
    CHECK(throttle_encoded_count == 5);
    CHECK(throttle_encoded_us[0] == 3000000 && throttle_encoded_key[0] && throttle_delivered_key[0]);
    CHECK(throttle_encoded_us[1] == 3044444 && throttle_encoded_key[1] && throttle_delivered_key[1]);
    CHECK(throttle_encoded_us[2] == 3088888 && !throttle_encoded_key[2] && !throttle_delivered_key[2]);
    CHECK(throttle_encoded_us[3] == 3500000 && throttle_encoded_us[4] == 3544444);

    /* 5. YUV420_PAIRED MJPEG also enforces 125 ms (8 fps) pacing even without decode_audio. */
    pictures = 0U;
    stamps[0] = stamps[1] = 0;
    camera_desc = (xiaotai_camera_desc_t){
        .formats = XIAOTAI_CAMERA_YUV420_PAIRED, .max_width = 320, .max_height = 240, .row_align = 16,
    };
    cfg = (xiaotai_media_config_t){.video = XIAOTAI_VIDEO_MJPEG};
    use_camera_clock = true;
    assert(!xiaotai_media_prepare(9, &cfg) && !xiaotai_media_start(9));
    assert(!poll_video(9, sink) && !poll_video(9, sink));
    assert(!xiaotai_media_stop(9, 0));
    use_camera_clock = false;
    assert(pictures == 2U && stamps[1] - stamps[0] == 125000LL);
    assert(borrowed == returned && loans == releases && opens == closes);

    /* A paused encoder may retain its allocation, never a frame loan or
     * a dependency on the previous GOP. */
    throttle_mode = true;
    throttle_encoded_count = throttle_delivered_count = 0;
    camera_desc.formats = XIAOTAI_CAMERA_YUV422;
    cfg = (xiaotai_media_config_t){.video = XIAOTAI_VIDEO_H264};
    assert(!xiaotai_media_prepare(10, &cfg) && !xiaotai_media_start(10));
    assert(!poll_video(10, throttle_sink) && !poll_video(10, throttle_sink));
    assert(throttle_delivered_key[0] && !throttle_delivered_key[1]);
    assert(!xiaotai_media_set_inputs(10, false, XIAOTAI_MEDIA_CAMERA_OFF));
    assert(!powered && loans == releases && borrowed == returned);
    assert(!xiaotai_media_set_inputs(10, false, XIAOTAI_MEDIA_CAMERA_LIVE));
    assert(!poll_video(10, throttle_sink) && throttle_delivered_key[2]);
    assert(!xiaotai_media_stop(10, 0) && opens == closes && loans == releases);

    test_teardown_release_fail_closed();

    xiaotai_signal_deinit(&delta_ready);
    xiaotai_signal_deinit(&allow_delta);
    xiaotai_signal_deinit(&entered);
    xiaotai_signal_deinit(&resume);
}
