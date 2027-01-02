// SPDX-License-Identifier: MIT
/* Script both ends of the public frame exchange. Only the media clock is
 * synthetic. The controller and workers still use the real lock and signals. */
#define _POSIX_C_SOURCE 200809L
#include "../src/encoder.h"
#include "xiaotai/board_ops.h"
#include "xiaotai/media.h"
#include "xiaotai/port/os.h"
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef XIAOTAI_DEVICE_PLAYOUT
#define XIAOTAI_DEVICE_PLAYOUT 0
#endif

#define CHECK(expr) do { if (!(expr)) { printf("line %d: %s\n", __LINE__, #expr); abort(); } } while (0)
#define AWAIT(expr) do { for (int i = 0; !(expr); ++i) { CHECK(i < 3000); xiaotai_delay_ms(1); } } while (0)

static _Atomic int64_t now_us;
static atomic_uint opens;
static _Thread_local bool reopening;
int64_t __wrap_xiaotai_time_us(void) { return now_us; }
bool __wrap_xiaotai_mem_has_external(void) { return false; }

static atomic_uint windows, first, flushes, summaries;
static char video[384], queue[160], flush[160];
static atomic_uint writes;
enum { ROUNDS = 10 };
static unsigned first_at[ROUNDS];
static bool natural;

int __wrap_fprintf(FILE *file, const char *format, ...)
{
    (void)file;
    char line[512];
    va_list args;
    va_start(args, format);
    int n = vsnprintf(line, sizeof line, format, args);
    va_end(args);
    if (strstr(line, "uplink_mjpeg")) {
        CHECK(n > 0 && (size_t)n < sizeof video);
        memcpy(video, line, n + 1);
        ++windows;
    } else if (strstr(line, "playback_first")) {
        CHECK(first < ROUNDS && strstr(line, "samples=320"));
        first_at[first] = writes;
        ++first;
    } else if (strstr(line, "playback_flush")) {
        CHECK(n > 0 && (size_t)n < sizeof flush);
        memcpy(flush, line, n + 1);
        ++flushes;
    } else if (strstr(line, "playback_queue")) {
        CHECK(n > 0 && (size_t)n < sizeof queue);
        memcpy(queue, line, n + 1);
        ++summaries;
    }
    return n;
}

static xiaotai_err_t ok(void *ctx) { (void)ctx; return XIAOTAI_OK; }
static xiaotai_err_t power(void *ctx, bool on) { (void)on; return ok(ctx); }
static xiaotai_err_t open_camera(void *ctx, const xiaotai_camera_mode_t *mode)
{
    (void)mode;
    ++opens;
    return ok(ctx);
}

enum { EMPTY, INVALID, ENCODE_ERROR, SMALL, LARGE, REOPEN };
static atomic_uint request, polls, releases;
static atomic_bool stall;
static unsigned frame_id;
static uint8_t *image;
static bool native;

static xiaotai_err_t borrow(void *ctx, xiaotai_camera_frame_t *frame)
{
    (void)ctx;
    frame_id = atomic_exchange(&request, EMPTY);
    if (!frame_id) {
        ++polls;
        return XIAOTAI_ERR_NOT_FOUND;
    }
    if (frame_id == REOPEN) {
        reopening = true;
        return XIAOTAI_FAIL;
    }
    *frame = (xiaotai_camera_frame_t){.data = image, .size = frame_id == INVALID ? 0 : 500,
        .format = native ? XIAOTAI_CAMERA_JPEG : XIAOTAI_CAMERA_YUV422};
    return XIAOTAI_OK;
}

static xiaotai_err_t release(void *ctx, xiaotai_camera_frame_t *frame)
{
    CHECK(frame->data == image);
    ++releases;
    return ok(ctx);
}

static const xiaotai_camera_t *camera(void *ctx, size_t index)
{
    (void)ctx;
    static xiaotai_camera_t cam = {
        .desc = {.max_width = 2, .max_height = 2}, .set_power = power,
        .open = open_camera, .close = ok, .borrow = borrow, .release = release,
    };
    cam.desc.formats = native ? XIAOTAI_CAMERA_JPEG : XIAOTAI_CAMERA_YUV422;
    return index ? NULL : &cam;
}

static xiaotai_err_t query(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc)
{
    return mode->format == desc->formats ? XIAOTAI_OK : XIAOTAI_FAIL;
}

static xiaotai_err_t open_encoder(const xiaotai_camera_mode_t *mode, const xiaotai_camera_desc_t *desc,
                                  xiaotai_h264_profile_t profile, media_encoder_t **out)
{
    (void)profile;
    *out = (media_encoder_t *)image;
    return query(mode, desc);
}

static xiaotai_err_t encode(media_encoder_t *encoder, const xiaotai_camera_frame_t *raw, bool force,
                            xiaotai_media_frame_t *frame)
{
    (void)force;
    CHECK((void *)encoder == image && raw->data == image);
    now_us += frame_id == SMALL ? 100 : 300;
    if (frame_id == ENCODE_ERROR) return XIAOTAI_FAIL;
    *frame = (xiaotai_media_frame_t){.format = XIAOTAI_FRAME_MJPEG, .data = image,
                                     .size = frame_id == SMALL ? 500 : 1000, .key = true};
    return XIAOTAI_OK;
}

static xiaotai_err_t retire(media_encoder_t *encoder, const xiaotai_media_frame_t *frame)
{
    CHECK(frame->data == image);
    return ok(encoder);
}
static xiaotai_err_t close_encoder(media_encoder_t *encoder) { return ok(encoder); }

const media_encoder_ops_t *__wrap_media_encoder_for(xiaotai_video_mode_t mode)
{
    static const media_encoder_ops_t ops = {XIAOTAI_CAMERA_YUV422, query, open_encoder, encode, retire, close_encoder};
    return mode == XIAOTAI_VIDEO_MJPEG ? &ops : NULL;
}

static xiaotai_frame_result_t outcome;
static bool taken;
static xiaotai_frame_result_t sink(uint64_t g, const xiaotai_media_frame_t *frame)
{
    CHECK(g && frame->data == image);
    taken = true;
    return outcome;
}

static void capture(unsigned g, unsigned id, xiaotai_frame_result_t result)
{
    unsigned done = releases + 1;
    outcome = result;
    taken = false;
    request = id;
    if (id == SMALL || id == LARGE) {
        for (int i = 0; !taken; ++i) {
            CHECK(i < 3000);
            xiaotai_frame_result_t r = xiaotai_media_take(g, XIAOTAI_FRAME_VIDEO, sink);
            CHECK(r == (taken ? result : XIAOTAI_FRAME_AGAIN));
            if (!taken) xiaotai_delay_ms(1);
        }
    }
    AWAIT(releases == done);
}

static void advance(int64_t stamp)
{
    now_us = stamp;
    unsigned target = polls + 3;
    AWAIT(polls >= target);
}

static void video_test(void)
{
    _Alignas(max_align_t) uint8_t bytes[1000] = {255, 216, [498] = 255, 217, [998] = 255, 217};
    image = bytes;
    const xiaotai_media_config_t cfg = {.video = XIAOTAI_VIDEO_MJPEG};
    CHECK(!xiaotai_media_prepare(1, &cfg) && !xiaotai_media_start(1));
    advance(0);
    capture(1, INVALID, 0);
    for (unsigned i = 0; i < 2; ++i) capture(1, ENCODE_ERROR, 0);
    capture(1, SMALL, XIAOTAI_FRAME_OK);
    capture(1, LARGE, XIAOTAI_FRAME_OK);
    for (unsigned i = 0; i < 3; ++i) capture(1, LARGE, XIAOTAI_FRAME_AGAIN);
    for (unsigned i = 0; i < 4; ++i) capture(1, LARGE, XIAOTAI_FRAME_FAILED);
    advance(1999999);
    CHECK(!windows);
    advance(2000000);
    CHECK(windows == 1);
    CHECK(strstr(video, "enc_fps=4.5 tx_fps=1.0 bitrate_kbps=6 avg_bytes=750 peak_bytes=1000 encode_avg_us=277 "));
    CHECK(strstr(video, "drop_invalid=1 drop_encode=2 drop_queue=3 drop_send=4\n"));
    advance(4000000);
    CHECK(windows == 1);
    capture(1, LARGE, XIAOTAI_FRAME_OK);
    advance(4500000);
    advance(4100000); /* Roll back within a window. */
    capture(1, INVALID, 0);
    advance(6100000);
    CHECK(windows == 2 && strstr(video, "enc_fps=0.0 tx_fps=0.0 bitrate_kbps=0 avg_bytes=0 peak_bytes=0 "
                                       "encode_avg_us=0 drop_invalid=1 drop_encode=0 drop_queue=0 drop_send=0"));
    capture(1, INVALID, 0);
    CHECK(xiaotai_media_stop(1, 0) == XIAOTAI_MEDIA_IO);
    native = true;
    CHECK(!xiaotai_media_prepare(2, &cfg) && !xiaotai_media_start(2));
    advance(6100000);
    capture(2, SMALL, XIAOTAI_FRAME_OK);
    advance(8100000);
    CHECK(windows == 3 && strstr(video, "enc_fps=0.5 tx_fps=0.5 bitrate_kbps=2 avg_bytes=500 peak_bytes=500 "
                                       "encode_avg_us=0 drop_invalid=0"));
    capture(2, LARGE, XIAOTAI_FRAME_OK);
    request = REOPEN;
    AWAIT(opens == 3);
    advance(8120000);
    capture(2, SMALL, XIAOTAI_FRAME_OK);
    advance(10119999);
    CHECK(windows == 3);
    advance(10120000);
    CHECK(windows == 4 && strstr(video, "enc_fps=0.5 tx_fps=0.5 bitrate_kbps=2 "));
    /* Keep the slot pinned over a whole window. Only the next window
     * may charge the delivery, even though the bytes have not moved. */
    stall = true;
    request = SMALL;
    AWAIT(windows == 5);
    CHECK(strstr(video, "enc_fps=0.5 tx_fps=0.0 bitrate_kbps=0 avg_bytes=0 peak_bytes=0 "));
    unsigned done = releases + 1;
    CHECK(!xiaotai_media_take(2, XIAOTAI_FRAME_VIDEO, sink));
    AWAIT(releases == done);
    advance(14120000);
    CHECK(windows == 6 && strstr(video, "enc_fps=0.0 tx_fps=0.5 bitrate_kbps=2 avg_bytes=500 peak_bytes=500 "));
    CHECK(xiaotai_media_stop(2, 0) == XIAOTAI_MEDIA_IO);
}

static xiaotai_signal_t entered, resume;
static atomic_bool idle;
static _Thread_local bool output;
static xiaotai_err_t volume(void *ctx, uint8_t level) { (void)level; return ok(ctx); }

static xiaotai_err_t play(void *ctx, void *samples, size_t bytes)
{
    output = true;
    CHECK(bytes == 640);
    bool audible = false;
    for (unsigned i = 0; i < 320; ++i) audible |= ((int16_t *)samples)[i] != 0;
    unsigned i = ++writes;
    if (natural) return ok(ctx);
    CHECK(audible == (i > 3));
    if (i == 3) {
        xiaotai_signal_give(&entered);
        CHECK(xiaotai_signal_take(&resume, 3000));
    }
    if (i == 4 || i == 8 || i == 14) return XIAOTAI_FAIL;
    if (i == 23) now_us += 600000;
    return ok(ctx);
}

bool __real_xiaotai_signal_take(xiaotai_signal_t *, uint32_t);
bool __wrap_xiaotai_signal_take(xiaotai_signal_t *signal, uint32_t ms)
{
    if (ms == 2000 && atomic_exchange(&stall, false)) {
        now_us += 2000000;
        return false;
    }
    if (reopening && ms == 20) {
        reopening = false;
        now_us += 20000;
        return false;
    }
    if (output && ms == XIAOTAI_WAIT_FOREVER) idle = true;
    return __real_xiaotai_signal_take(signal, ms);
}

bool __real_xiaotai_media_bridge_close(xiaotai_media_bridge_t *bridge);
bool __wrap_xiaotai_media_bridge_close(xiaotai_media_bridge_t *bridge)
{
    now_us += 321;
    return __real_xiaotai_media_bridge_close(bridge);
}

static const xiaotai_audio_output_t *speaker(void *ctx, size_t i)
{
    (void)ctx;
    static const xiaotai_audio_output_t p = {
        .desc = {.rate_hz = 16000, .channels = 1, .encoding = XIAOTAI_AUDIO_PCM16},
        .info = {.max_write_frames = 320, .flags = XIAOTAI_AUDIO_OUTPUT_PACED},
        .open = ok, .close = ok, .write = play, .set_volume = volume};
    return i ? NULL : &p;
}

const xiaotai_board_ops_t *xiaotai_board_selected(void)
{
    static const xiaotai_board_ops_t board = {.camera = camera, .audio_output = speaker};
    return &board;
}

static xiaotai_frame_result_t submit(void)
{
    uint8_t data[160] = {0};
    const xiaotai_media_frame_t f = {.format = XIAOTAI_FRAME_PCMA, .data = data, .size = sizeof data};
    return xiaotai_media_submit(1, &f);
}

static void playback_test(void)
{
    now_us = 1000000;
    const xiaotai_media_config_t cfg = {.decode_audio = true, .playback = true};
    CHECK(!xiaotai_signal_init(&entered) && !xiaotai_signal_init(&resume));
    CHECK(!xiaotai_media_set_output(0, true));
    CHECK(!xiaotai_media_prepare_profile(1, &cfg, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE));
    CHECK(!xiaotai_media_start(1));
    for (int i = 0; i < 3; ++i) CHECK(!submit());
    CHECK(xiaotai_signal_take(&entered, 3000));
    for (int i = 0; i < 20; ++i) CHECK(!submit());
    CHECK(submit() == XIAOTAI_FRAME_AGAIN && submit() == XIAOTAI_FRAME_AGAIN);
    CHECK(writes == 3);
    CHECK(!first);
    CHECK(!xiaotai_media_set_output(80, false));
    xiaotai_signal_give(&resume);
    AWAIT(idle);
    CHECK(first == 1 && first_at[0] == 5);
    CHECK(!submit() && !submit() && !submit());
    AWAIT(writes == 26);
    CHECK(first == 2 && first_at[1] == 24);
    CHECK(!xiaotai_media_flush_playback(1));
    CHECK(flushes == 1 && strstr(flush, "flush_us=321"));
    CHECK(!submit() && !submit() && !submit());
    AWAIT(writes == 29);
    CHECK(xiaotai_media_stop(1, 0) == XIAOTAI_MEDIA_IO);
    CHECK(first == 3 && first_at[2] == 27);
    CHECK(summaries == 1 && strstr(queue, "underrun=1 overflow=2 write_fail=3\n"));
    xiaotai_signal_deinit(&entered);
    xiaotai_signal_deinit(&resume);
}

/* Three contiguous packets, then drain the DMA tail or the entire
 * concealment budget. No explicit end marker or flush between rounds. */
static void natural_rounds(void)
{
    natural = true;
    now_us = 1000000;
    const xiaotai_media_config_t cfg = {.decode_audio = true, .playback = true};
    CHECK(!xiaotai_media_prepare_profile(1, &cfg, XIAOTAI_PLAYBACK_BURST, XIAOTAI_H264_LIVE));
    CHECK(!xiaotai_media_start(1));
    for (unsigned round = 0; round < ROUNDS; ++round) {
        unsigned before = writes;
        idle = false;
        uint8_t data[160] = {0};
        for (unsigned i = 0; i < 3; ++i) {
            const xiaotai_media_frame_t f = {.format = XIAOTAI_FRAME_PCMA, .data = data, .size = sizeof data,
                                             .timestamp_ms = round * 1000 + i * 20};
            CHECK(!xiaotai_media_submit(1, &f));
        }
        now_us += 500000;
        AWAIT(writes >= before + 3);
        now_us += 500000;
        AWAIT(idle);
        CHECK(first == round + 1 && first_at[round] == before + 1);
        CHECK(!flushes);
    }
    CHECK(!xiaotai_media_stop(1, 0));
}

int main(int argc, char **argv)
{
    CHECK(!unsetenv("XIAOTAI_HOST_LOG_QUIET"));
    setbuf(stdout, NULL);
    CHECK(argc <= 2 && !xiaotai_hal_init());
    if (argc == 2 && !strcmp(argv[1], "video")) video_test();
    else if ((argc == 2 && !strcmp(argv[1], "rounds")) || XIAOTAI_DEVICE_PLAYOUT) natural_rounds();
    else playback_test();
    return 0;
}
