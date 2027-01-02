// SPDX-License-Identifier: MIT
/* Fake devices exercise the real HAL bridge. No host hardware is advertised. */
#include "xiaotai/board_ops.h"
#ifdef XIAOTAI_VIDEO_CAMERA
#include "encoder_internal.h"
#include "xiaotai_mem_host.h"
#include "xiaotai/port/codec.h"
static xiaotai_chip_cap_t cap;
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    static const xiaotai_chip_cap_t api = {.struct_size = sizeof(api), .major = 1, .minor = 8};
    return id == XIAOTAI_CHIP_DISCOVERY ? &api : id == XIAOTAI_CHIP_CODEC ? &cap : NULL;
}
#endif
#ifdef XIAOTAI_VIDEO_ENCODER_JPEG_HW
#include "video_encoder_internal.h"
#endif
#include "xiaotai/hal_video_encoder.h"
#undef NDEBUG
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_hal_video_encoder_t encoder_t;
typedef xiaotai_hal_video_packet_t packet_t;
static const xiaotai_board_ops_t board;
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &board; }

static _Alignas(16) uint8_t raw[640 * 480 * 2];
static xiaotai_camera_frame_t frame = {.data = raw,
                                       .size = 320 * 240 * 2,
                                       .width = 320,
                                       .height = 240,
                                       .rows = 240,
                                       .format = XIAOTAI_CAMERA_YUV420_PAIRED,
                                       .captured_us = 123456};
#if defined(XIAOTAI_VIDEO_CAMERA) && !defined(XIAOTAI_VIDEO_ENCODER_JPEG_HW)
static const uint8_t key[] = {0, 0, 0, 1, 0x67, 66, 0, 30, 0x80, 0, 0, 1, 0x68, 1, 0x80, 0, 0, 1, 0x65, 0x80};
static const uint8_t delta[] = {0, 0, 1, 0x41, 0x80};
static const uint8_t late[] = {0, 0, 1, 0x65, 1, 0, 0, 1, 0x67, 1, 0, 0, 1, 0x68, 1};
static const uint8_t mixed[] = {0, 0, 1, 0x41, 1, 0, 0, 1, 0x65, 1};
#endif
/* Minimal grey Baseline 4:2:0 JPEG. One quantizer, two one-symbol Huffman
 * tables and 300 MCUs of six zero DC differences and EOBs (450 bytes). */
static uint8_t jpeg[2 + 69 + 40 + 19 + 14 + 450 + 2];
static void make_jpeg(uint16_t w, uint16_t h)
{
    const uint8_t prefix[] = {255, 216, 255, 219, 0, 67, 0};
    const uint8_t tables[] = {255, 196, 0, 38, 0, 1, [22] = 16, 1, [39] = 0};
    const uint8_t scan[] = {
        255, 192, 0, 17, 8, (uint8_t)(h >> 8), (uint8_t)(h & 0xFF), (uint8_t)(w >> 8), (uint8_t)(w & 0xFF),
        3, 1, 0x22, 0, 2, 0x11, 0, 3, 0x11, 0,
        255, 218, 0, 12, 3, 1, 0, 2, 0, 3, 0, 0, 63, 0,
    };
    memset(jpeg, 0, sizeof(jpeg));
    memcpy(jpeg, prefix, sizeof(prefix));
    memset(jpeg + sizeof(prefix), 1, 64);
    memcpy(jpeg + 71, tables, sizeof(tables));
    memcpy(jpeg + 111, scan, sizeof(scan));
    jpeg[sizeof(jpeg) - 2] = 255;
    jpeg[sizeof(jpeg) - 1] = 217;
}
static unsigned opens, closes, loans, returns;
static xiaotai_err_t error;
static encoder_t *handle;
static packet_t packet;

#ifdef XIAOTAI_VIDEO_CAMERA
static bool hardware, forced;
static unsigned calls;
static atomic_bool hold, entered;
static xiaotai_h264_packet_t output;
static int hdev;

bool xiaotai_h264_available(void) { return hardware; }
xiaotai_err_t xiaotai_h264_open(const xiaotai_h264_config_t *c, xiaotai_h264_encoder_t **out)
{
    assert(c->fps == 30 && c->key_interval == 30 && c->bitrate_bps == 800000);
    assert(c->min_qp == 20 && c->max_qp == 40 && c->rows == 240);
    if (error) return error;
    *out = (void *)&hdev;
    ++opens;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_h264_encode(xiaotai_h264_encoder_t *e, const xiaotai_camera_frame_t *f, bool force,
                                  xiaotai_h264_packet_t *p)
{
    assert((void *)e == &hdev && f == &frame);
    ++calls;
    forced = force;
    entered = true;
    while (hold) {
    }
    *p = output;
    return error;
}
xiaotai_err_t xiaotai_h264_finish(xiaotai_h264_encoder_t *e)
{
    assert((void *)e == &hdev);
    ++closes;
    return error;
}
#ifndef XIAOTAI_VIDEO_ENCODER_JPEG_HW
static int jdev;
static unsigned cancels;
static bool waiting, stuck, direct, reject, overwrite;
static const uint8_t *loan;
static uint8_t *destination;
static uint32_t jpeg_capacity = 1024;
static unsigned close_failures;
static xiaotai_err_t open_quality(const xiaotai_stream_config_t *c, uint32_t q, xiaotai_stream_t **out,
                                   uint32_t *align)
{
    assert(c->mode == XIAOTAI_CODEC_JPEG_ENCODE && c->format == XIAOTAI_FORMAT_YUYV);
    assert(c->width == 320 && c->height == 240 && q == 60);
    *out = (void *)&jdev;
    *align = 16;
    ++opens;
    return XIAOTAI_OK;
}
static xiaotai_err_t open_default(const xiaotai_stream_config_t *c, xiaotai_stream_t **s, uint32_t *align)
{
    (void)c;
    (void)s;
    (void)align;
    return XIAOTAI_FAIL;
}
static xiaotai_err_t submit(xiaotai_stream_t *s, const uint8_t *data, const xiaotai_buffer_t *b,
                             const uint8_t *ref, uint8_t *out, uint32_t capacity, xiaotai_job_t **job)
{
    assert(!waiting && (void *)s == &jdev && !ref && !((uintptr_t)data % 16) && !((uintptr_t)out % 16));
    assert(b->stride == 640 && b->bytes == 153600 && b->capacity == b->bytes && capacity == jpeg_capacity);
    assert(!memcmp(data, frame.data, b->bytes));
    assert((data == frame.data) == direct);
    if (reject) return XIAOTAI_ERR_BUSY;
    loan = direct ? NULL : data;
    destination = out;
    memcpy(out, jpeg, sizeof jpeg);
    *job = (void *)&jdev;
    waiting = true;
    return XIAOTAI_OK;
}
static xiaotai_err_t collect(xiaotai_job_t *job, uint32_t ms, xiaotai_err_t *result, uint32_t *size)
{
    (void)ms;
    assert(waiting && (void *)job == &jdev);
    if (overwrite) {
        raw[0] = 13;
        overwrite = false;
    }
    assert(destination[0] == jpeg[0]);
    if (error == XIAOTAI_ERR_TIMEOUT) return error;
    waiting = false;
    *size = error ? 0 : sizeof jpeg;
    *result = error;
    return XIAOTAI_OK;
}
static xiaotai_err_t cancel(xiaotai_job_t *job, uint32_t ms)
{
    (void)ms;
    assert(waiting && (void *)job == &jdev);
    ++cancels;
    assert(cancels < 10);
    if (stuck) return XIAOTAI_ERR_TIMEOUT;
    waiting = false;
    return XIAOTAI_OK;
}
static xiaotai_err_t finish(xiaotai_stream_t *s, uint32_t ms)
{
    (void)ms;
    assert((void *)s == &jdev);
    if (waiting) return XIAOTAI_ERR_BUSY;
    if (close_failures) {
        --close_failures;
        return XIAOTAI_FAIL;
    }
    ++closes;
    return XIAOTAI_OK;
}

static void jpeg_input(uint32_t minor, uint32_t feature, bool borrow)
{
    const xiaotai_jpeg_config_t config = {320, 240, 60};
    const int64_t base = xiaotai_mem_host_outstanding();
    cap.minor = minor;
    cap.features = XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_QUALITY | feature;
    xiaotai_jpeg_encoder_t *e;
    xiaotai_jpeg_packet_t p;
    jpeg_capacity = borrow ? frame.size : 1024;
    assert(!xiaotai_jpeg_open_reserved(&config, jpeg_capacity, &e));
    assert(xiaotai_mem_host_outstanding() == base + (borrow ? 2 : 3));
    cap.features ^= XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT; /* Snapshot belongs to this open. */
    direct = borrow;
    raw[0] = 42;
    reject = true;
    assert(xiaotai_jpeg_encode(e, &frame, &p) == XIAOTAI_ERR_BUSY && !waiting && !p.data);
    reject = false;
    overwrite = true;
    assert(!xiaotai_jpeg_encode(e, &frame, &p) && p.data == destination);
    assert(raw[0] == 13 && (borrow || loan[0] == 42));
    if (borrow) {
        direct = false;
        frame.data = raw + 1;
        xiaotai_mem_host_fail_nth(1);
        assert(xiaotai_jpeg_encode(e, &frame, &p) == XIAOTAI_ERR_NO_MEM && !waiting);
        assert(!xiaotai_jpeg_encode(e, &frame, &p));
        assert(xiaotai_mem_host_outstanding() == base + 3);
        frame.data = (const uint8_t *)(UINTPTR_MAX - 15U);
        assert(xiaotai_jpeg_encode(e, &frame, &p) == XIAOTAI_ERR_INVALID_SIZE && !waiting);
        frame.data = destination; /* Valid full-size storage but aliases the output. */
        memset(destination, 42, frame.size);
        assert(!xiaotai_jpeg_encode(e, &frame, &p) && loan[0] == 42);
        frame.data = raw;
        ++frame.size; /* Device tail is not part of the packed image. */
        assert(!xiaotai_jpeg_encode(e, &frame, &p));
        --frame.size;
        assert(xiaotai_mem_host_outstanding() == base + 3);
        direct = true;
    }
    raw[0] = 42;
    error = XIAOTAI_ERR_TIMEOUT;
    stuck = overwrite = true;
    cancels = 0;
    assert(xiaotai_jpeg_encode(e, &frame, &p) == error && waiting && !p.data);
    assert(xiaotai_jpeg_encode(e, &frame, &p) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_jpeg_finish(e) == XIAOTAI_ERR_BUSY && waiting);
    assert(raw[0] == 13 && (borrow || loan[0] == 42) && destination[0] == 255);
    stuck = false;
    error = 0;
    assert(!xiaotai_jpeg_open_reserved(&config, jpeg_capacity, &e) && !waiting);
    assert(!xiaotai_jpeg_finish(e) && xiaotai_mem_host_outstanding() == base);
}
#endif
#endif

#ifdef XIAOTAI_VIDEO_ENCODER_JPEG_HW
static bool hw_jpeg_avail = true;
static int jhw_dev;
static size_t hw_last_in_size;
static xt_video_encoder_jpeg_config_t hw_last_cfg;

bool xt_video_encoder_jpeg_available(void) { return hw_jpeg_avail; }

xiaotai_err_t xt_video_encoder_jpeg_open(const xt_video_encoder_jpeg_config_t *c,
                                         xt_video_encoder_jpeg_t **out)
{
    assert(c != NULL && out != NULL);
    hw_last_cfg = *c;
    if (error) return error;
    *out = (void *)&jhw_dev;
    ++opens;
    return XIAOTAI_OK;
}

xiaotai_err_t xt_video_encoder_jpeg_encode(xt_video_encoder_jpeg_t *e,
                                           const uint8_t *yuv420_paired, size_t in_size,
                                           xt_video_encoder_jpeg_packet_t *p)
{
    assert((void *)e == &jhw_dev && yuv420_paired == frame.data);
    hw_last_in_size = in_size;
    *p = (xt_video_encoder_jpeg_packet_t){jpeg, sizeof(jpeg), 7};
    return error;
}

xiaotai_err_t xt_video_encoder_jpeg_close(xt_video_encoder_jpeg_t *e)
{
    assert((void *)e == &jhw_dev);
    ++closes;
    return error;
}
#endif

static void *deliver(void *arg)
{
    (void)arg;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_OK);
    ++loans;
    return NULL;
}
static void retire(void)
{
    packet_t copy = packet;
    assert(xiaotai_hal_video_encoder_release(handle, &copy) == XIAOTAI_ERR_INVALID_STATE);
    ++packet.size;
    assert(xiaotai_hal_video_encoder_release(handle, &packet) == XIAOTAI_ERR_INVALID_STATE);
    packet = copy;
    assert(xiaotai_hal_video_encoder_release(handle, &packet) == XIAOTAI_OK);
    ++returns;
    assert(!packet.data && !packet.size && !packet.release_ctx);
    assert(xiaotai_hal_video_encoder_release(handle, &packet) == XIAOTAI_ERR_INVALID_STATE);
}

int main(void)
{
    xiaotai_hal_video_encoder_caps_t caps;
    assert(xiaotai_hal_video_encoder_query(XIAOTAI_CODEC_JPEG, &caps) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_init() == XIAOTAI_OK);

#if defined(XIAOTAI_VIDEO_CAMERA) && !defined(XIAOTAI_VIDEO_ENCODER_JPEG_HW)
    /* Original S3 YUV422 + H.264 regression suite (zero behavior regression). */
    xiaotai_hal_video_encoder_config_t c = {.codec = XIAOTAI_CODEC_H264,
                                            .input = {320, 240, XIAOTAI_CAMERA_YUV420_PAIRED, 30},
                                            .rows = 240,
                                            .bitrate_bps = 800000,
                                            .key_interval = 30,
                                            .min_qp = 20,
                                            .max_qp = 40};
    assert(xiaotai_hal_video_encoder_query(c.codec, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    hardware = true;
    assert(xiaotai_hal_video_encoder_query(c.codec, &caps) == XIAOTAI_OK);
    assert(caps.input_formats == frame.format && caps.max_width == 1920 && caps.max_height == 2032);
    c.output_capacity = 127;
    assert(xiaotai_hal_video_encoder_open(&c, &handle) == XIAOTAI_ERR_NOT_SUPPORTED);
    c.output_capacity = 128;
    error = XIAOTAI_ERR_NO_MEM;
    assert(xiaotai_hal_video_encoder_open(&c, &handle) == error && !handle);
    error = 0;
    assert(xiaotai_hal_video_encoder_open(&c, &handle) == XIAOTAI_OK);
    encoder_t *other;
    assert(xiaotai_hal_video_encoder_open(&c, &other) == XIAOTAI_ERR_BUSY && !other);
    const xiaotai_hal_video_encoder_config_t jc = {.codec = XIAOTAI_CODEC_JPEG,
                                                   .input = {320, 240, XIAOTAI_CAMERA_YUV422, 0},
                                                   .quality = 60,
                                                   .rows = 240,
                                                   .output_capacity = 1024};
    xiaotai_codec_jpeg_ops_t ops = {
        .stream = {.open = open_default, .submit = submit, .wait = collect, .cancel = cancel, .close = finish}};
    const uint32_t bits = XIAOTAI_CODEC_JPEG_ENCODE | XIAOTAI_CODEC_JPEG_QUALITY;
    cap = (xiaotai_chip_cap_t){sizeof(cap), XIAOTAI_CHIP_CODEC, 1, 1, 0, bits, 153600, sizeof(ops), &ops};
    assert(xiaotai_hal_video_encoder_query(jc.codec, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.minor = 2;
    cap.ops_size = sizeof(ops.stream);
    xiaotai_jpeg_encoder_t *stub;
    assert(xiaotai_jpeg_open(NULL, &stub) == XIAOTAI_ERR_INVALID_SIZE && !stub);
    cap.ops_size = sizeof(ops);
    assert(xiaotai_hal_video_encoder_query(jc.codec, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    ops.open_jpeg = open_quality;
    cap.features = XIAOTAI_CODEC_JPEG_ENCODE;
    assert(xiaotai_hal_video_encoder_query(jc.codec, &caps) == XIAOTAI_ERR_NOT_SUPPORTED);
    cap.features = bits;
    assert(xiaotai_hal_video_encoder_query(jc.codec, &caps) == XIAOTAI_OK && caps.input_formats == jc.input.format);
    /* Bitmask check: 0 and multi-bit formats rejected with INVALID_ARG; wrong single bit rejected with NOT_SUPPORTED. */
    xiaotai_hal_video_encoder_config_t bad_fmt = jc;
    bad_fmt.input.format = 0U;
    assert(xiaotai_hal_video_encoder_open(&bad_fmt, &other) == XIAOTAI_ERR_INVALID_ARG && !other);
    bad_fmt.input.format = XIAOTAI_CAMERA_YUV422 | XIAOTAI_CAMERA_YUV420_PAIRED;
    assert(xiaotai_hal_video_encoder_open(&bad_fmt, &other) == XIAOTAI_ERR_INVALID_ARG && !other);
    bad_fmt.input.format = XIAOTAI_CAMERA_YUV420_PAIRED;
    assert(xiaotai_hal_video_encoder_open(&bad_fmt, &other) == XIAOTAI_ERR_NOT_SUPPORTED && !other);
    assert(xiaotai_hal_video_encoder_open(&jc, &other) == XIAOTAI_OK);
    frame.size = 1;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_ERR_INVALID_ARG && !calls);
    frame.size = 320 * 240 * 2;
    error = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == error && !packet.data);
    error = 0;
    const xiaotai_h264_packet_t bad[] = {{.data = delta, .size = sizeof(delta)},
                                         {.data = late, .size = sizeof(late)},
                                         {.data = mixed, .size = sizeof(mixed)},
                                         {.data = key, .size = 129},
                                         {.data = key, .size = sizeof(key) - 1}};
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); ++i) {
        output = bad[i];
        assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_FAIL);
        assert(forced && !packet.release_ctx);
    }
    output = (xiaotai_h264_packet_t){.data = key, .size = sizeof(key)};
    entered = false;
    hold = true;
    pthread_t worker;
    assert(!pthread_create(&worker, NULL, deliver, NULL));
    while (!entered) {
    }
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_ERR_BUSY && !closes);
    hold = false;
    assert(!pthread_join(worker, NULL));
    assert(xiaotai_hal_video_encoder_release(other, &packet) == XIAOTAI_ERR_INVALID_STATE);
    assert(forced && packet.key && packet.sps && packet.pps && packet.idr && packet.timestamp_ms == 123);
    retire();
    output = bad[0];
    for (unsigned i = 0; i < 100000; ++i) {
        deliver(NULL);
        assert(!forced && !packet.key && packet.data == delta);
        unsigned before = calls;
        assert(xiaotai_hal_video_encoder_encode(handle, &frame, true, &packet) == XIAOTAI_ERR_BUSY);
        assert(calls == before && packet.data == delta);
        assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_ERR_BUSY);
        retire();
    }
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, true, &packet) == XIAOTAI_FAIL && forced);
    output = (xiaotai_h264_packet_t){.data = key, .size = sizeof(key)};
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, true, &packet) == XIAOTAI_OK && forced);
    ++loans;
    retire();
    error = XIAOTAI_FAIL;
    assert(xiaotai_hal_video_encoder_close(handle) == error);
    error = 0;
    handle = other;
    frame.format = jc.input.format;
    frame.data = raw + 1;
    error = XIAOTAI_ERR_TIMEOUT;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == error && cancels == 1);
    error = XIAOTAI_ERR_INVALID_SIZE;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == error && !packet.data);
    error = 0;
    frame.captured_us = 0;
    make_jpeg(320, 240);
    jpeg[sizeof(jpeg) - 1] = 0;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_FAIL);
    make_jpeg(320, 240);
    jpeg[111 + 11] = 0x21;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_FAIL);
    make_jpeg(320, 240);
    deliver(NULL);
    assert(packet.key && !packet.sps && !packet.pps && !packet.idr && packet.size == sizeof jpeg);
    assert(!memcmp(packet.data, jpeg, sizeof jpeg));
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_ERR_BUSY);
    assert(!memcmp(packet.data, jpeg, sizeof jpeg));
    retire();
    stuck = true;
    error = XIAOTAI_ERR_TIMEOUT;
    frame.data = raw;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == error && waiting);
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_ERR_INVALID_STATE);
    stuck = false;
    error = 0;
    close_failures = 10;
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_FAIL && !waiting && close_failures);
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_video_encoder_open(&jc, &handle) == XIAOTAI_ERR_BUSY && !handle);
    close_failures = 0;
    assert(xiaotai_hal_video_encoder_open(&jc, &handle) == XIAOTAI_OK);
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_OK);
    error = XIAOTAI_ERR_INVALID_STATE;
    assert(xiaotai_hal_video_encoder_open(&c, &handle) == error && !handle);
    error = 0;
    assert(xiaotai_hal_video_encoder_open(&c, &handle) == XIAOTAI_ERR_INVALID_STATE && !handle);
    jpeg_input(4, XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT, false);
    jpeg_input(5, XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT, false);
    jpeg_input(5, XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT, true);
#else
    /* Hardware JPEG encoder HAL bridge suite (XIAOTAI_VIDEO_ENCODER_JPEG_HW=1). */
    assert(xiaotai_hal_video_encoder_query(XIAOTAI_CODEC_JPEG, &caps) == XIAOTAI_OK);
    assert(caps.input_formats == XIAOTAI_CAMERA_YUV420_PAIRED);
    assert(caps.max_width == 640U && caps.max_height == 480U && caps.max_fps == 0U);

    /* Bitmask validation & 16-pixel alignment validation. */
    xiaotai_hal_video_encoder_config_t jc = {
        .codec = XIAOTAI_CODEC_JPEG,
        .input = {640U, 480U, XIAOTAI_CAMERA_YUV420_PAIRED, 0U},
        .rows = 480U,
        .quality = 80U,
        .output_capacity = 2048U,
    };
    xiaotai_hal_video_encoder_config_t bad_cfg = jc;
    bad_cfg.input.format = 0U;
    assert(xiaotai_hal_video_encoder_open(&bad_cfg, &handle) == XIAOTAI_ERR_INVALID_ARG && !handle);
    bad_cfg.input.format = XIAOTAI_CAMERA_YUV420_PAIRED | XIAOTAI_CAMERA_YUV422;
    assert(xiaotai_hal_video_encoder_open(&bad_cfg, &handle) == XIAOTAI_ERR_INVALID_ARG && !handle);
    bad_cfg.input.format = XIAOTAI_CAMERA_YUV422;
    assert(xiaotai_hal_video_encoder_open(&bad_cfg, &handle) == XIAOTAI_ERR_NOT_SUPPORTED && !handle);

    /* Non-16-aligned dimensions rejected with NOT_SUPPORTED even though even. */
    bad_cfg = jc;
    bad_cfg.input.width = 322U;
    bad_cfg.input.height = 240U;
    bad_cfg.rows = 240U;
    assert(xiaotai_hal_video_encoder_open(&bad_cfg, &handle) == XIAOTAI_ERR_NOT_SUPPORTED && !handle);
    bad_cfg = jc;
    bad_cfg.input.width = 320U;
    bad_cfg.input.height = 242U;
    bad_cfg.rows = 242U;
    assert(xiaotai_hal_video_encoder_open(&bad_cfg, &handle) == XIAOTAI_ERR_NOT_SUPPORTED && !handle);

    /* Oversize rejected with NOT_SUPPORTED. */
    bad_cfg = jc;
    bad_cfg.input.width = 656U;
    assert(xiaotai_hal_video_encoder_open(&bad_cfg, &handle) == XIAOTAI_ERR_NOT_SUPPORTED && !handle);

    /* Valid 640x480 YUV420_PAIRED open -> min_bytes = 640*480*3/2 = 460800. */
    assert(xiaotai_hal_video_encoder_open(&jc, &handle) == XIAOTAI_OK && handle != NULL);
    assert(hw_last_cfg.width == 640U && hw_last_cfg.height == 480U && hw_last_cfg.quality == 80U &&
           hw_last_cfg.output_capacity == 2048U);

    frame.width = 640U;
    frame.height = 480U;
    frame.rows = 480U;
    frame.format = XIAOTAI_CAMERA_YUV420_PAIRED;
    frame.captured_us = 234567;
    /* 1 byte short of w*h*3/2 must be rejected with INVALID_ARG. */
    frame.size = 640U * 480U * 3U / 2U - 1U;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_ERR_INVALID_ARG);

    /* Exact w*h*3/2 succeeds and validates Baseline 4:2:0 framing. */
    frame.size = 640U * 480U * 3U / 2U;
    make_jpeg(640U, 480U);
    jpeg[sizeof(jpeg) - 1] = 0U; /* corrupted EOI -> FAIL */
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_FAIL);
    make_jpeg(640U, 480U);
    jpeg[111 + 11] = 0x21U; /* non-4:2:0 subsampling -> FAIL */
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_FAIL);
    make_jpeg(640U, 480U);
    deliver(NULL);
    assert(hw_last_in_size == 640U * 480U * 3U / 2U);
    assert(packet.key && !packet.sps && !packet.pps && !packet.idr && packet.encode_us == 7U &&
           packet.timestamp_ms == 234U);
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_ERR_BUSY);
    retire();
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_OK);

#ifdef XIAOTAI_VIDEO_CAMERA
    /* Coexistence with H.264 on P4: H.264 query & open still work independently. */
    hardware = true;
    assert(xiaotai_hal_video_encoder_query(XIAOTAI_CODEC_H264, &caps) == XIAOTAI_OK);
    assert(caps.input_formats == XIAOTAI_CAMERA_YUV420_PAIRED && caps.max_width == 1920U);
#endif
#endif

    assert(loans == returns && opens == closes);
    printf("opens=%u closes=%u loans=%u returns=%u\n", opens, closes, loans, returns);
    return 0;
}
