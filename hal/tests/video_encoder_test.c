// SPDX-License-Identifier: MIT
/* Fake devices exercise the real HAL bridge. No host hardware is advertised. */
#include "xiaotai/board_ops.h"
#include "encoder_internal.h"
#include "xiaotai/hal_video_encoder.h"
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef xiaotai_hal_video_encoder_t encoder_t;
typedef xiaotai_hal_video_packet_t packet_t;
static const xiaotai_board_ops_t board;
const xiaotai_board_ops_t *xiaotai_board_selected(void) { return &board; }

static _Alignas(16) uint8_t raw[320 * 240 * 2];
static xiaotai_camera_frame_t frame = {.data = raw,
                                       .size = sizeof(raw),
                                       .width = 320,
                                       .height = 240,
                                       .rows = 240,
                                       .format = XIAOTAI_CAMERA_YUV420_PAIRED,
                                       .captured_us = 123456};
static const uint8_t key[] = {0, 0, 0, 1, 0x67, 66, 0, 30, 0x80, 0, 0, 1, 0x68, 1, 0x80, 0, 0, 1, 0x65, 0x80};
static const uint8_t delta[] = {0, 0, 1, 0x41, 0x80};
static const uint8_t late[] = {0, 0, 1, 0x65, 1, 0, 0, 1, 0x67, 1, 0, 0, 1, 0x68, 1};
static const uint8_t mixed[] = {0, 0, 1, 0x41, 1, 0, 0, 1, 0x65, 1};
/* Minimal grey 320x240 JPEG. One quantizer, two one-symbol Huffman
 * tables and 300 MCUs of six zero DC differences and EOBs (450 bytes). */
static uint8_t jpeg[2 + 69 + 40 + 19 + 14 + 450 + 2];
static void make_jpeg(void)
{
    const uint8_t prefix[] = {255, 216, 255, 219, 0, 67, 0};
    const uint8_t tables[] = {255, 196, 0, 38, 0, 1, [22] = 16, 1, [39] = 0};
    const uint8_t scan[] = {255,  192, 0,   17,  8, 0,  240, 1, 64, 3, 1, 0x22, 0, 2, 0x11, 0, 3,
                            0x11, 0,   255, 218, 0, 12, 3,   1, 0,  2, 0, 3,    0, 0, 63,   0};
    memcpy(jpeg, prefix, sizeof(prefix));
    memset(jpeg + sizeof(prefix), 1, 64);
    memcpy(jpeg + 71, tables, sizeof(tables));
    memcpy(jpeg + 111, scan, sizeof(scan));
    jpeg[sizeof(jpeg) - 2] = 255;
    jpeg[sizeof(jpeg) - 1] = 217;
}
static bool hardware, forced;
static unsigned opens, closes, calls, loans, returns;
static xiaotai_err_t error;
static atomic_bool hold, entered;
static xiaotai_h264_packet_t output;
static encoder_t *handle;
static packet_t packet;
static int hdev, jdev;

bool xiaotai_h264_available(void) { return hardware; }
bool xiaotai_jpeg_available(void) { return true; }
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
xiaotai_err_t xiaotai_jpeg_open_reserved(const xiaotai_jpeg_config_t *c, size_t capacity, xiaotai_jpeg_encoder_t **out)
{
    assert(c->quality == 60 && capacity == 1024);
    *out = (void *)&jdev;
    ++opens;
    return XIAOTAI_OK;
}
xiaotai_err_t xiaotai_jpeg_encode(xiaotai_jpeg_encoder_t *e, const xiaotai_camera_frame_t *f, xiaotai_jpeg_packet_t *p)
{
    assert((void *)e == &jdev && f == &frame);
    *p = (xiaotai_jpeg_packet_t){jpeg, sizeof(jpeg), 5};
    return error;
}
xiaotai_err_t xiaotai_jpeg_finish(xiaotai_jpeg_encoder_t *e)
{
    assert((void *)e == &jdev);
    ++closes;
    return error;
}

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
    xiaotai_hal_video_encoder_config_t c = {.codec = XIAOTAI_CODEC_H264,
                                            .input = {320, 240, XIAOTAI_CAMERA_YUV420_PAIRED, 30},
                                            .rows = 240,
                                            .bitrate_bps = 800000,
                                            .key_interval = 30,
                                            .min_qp = 20,
                                            .max_qp = 40};
    assert(xiaotai_hal_video_encoder_query(c.codec, &caps) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_hal_video_encoder_open(&c, &handle) == XIAOTAI_ERR_INVALID_STATE && !handle);
    assert(xiaotai_hal_init() == XIAOTAI_OK);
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
    assert(xiaotai_hal_video_encoder_query(jc.codec, &caps) == XIAOTAI_OK && caps.input_formats == jc.input.format);
    assert(xiaotai_hal_video_encoder_open(&jc, &other) == XIAOTAI_OK);
    frame.size = 1;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_ERR_INVALID_ARG && !calls);
    frame.size = sizeof(raw);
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
    frame.captured_us = 0;
    make_jpeg();
    jpeg[sizeof(jpeg) - 1] = 0;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_FAIL);
    make_jpeg();
    jpeg[111 + 11] = 0x21;
    assert(xiaotai_hal_video_encoder_encode(handle, &frame, false, &packet) == XIAOTAI_FAIL);
    make_jpeg();
    deliver(NULL);
    assert(packet.key && !packet.sps && !packet.pps && !packet.idr && packet.encode_us == 5);
    retire();
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_OK);
    assert(xiaotai_hal_video_encoder_close(handle) == XIAOTAI_ERR_INVALID_STATE);
    error = XIAOTAI_ERR_INVALID_STATE;
    assert(xiaotai_hal_video_encoder_open(&c, &handle) == error && !handle);
    error = 0;
    assert(xiaotai_hal_video_encoder_open(&c, &handle) == XIAOTAI_ERR_INVALID_STATE && !handle);
    assert(loans == returns && opens == closes);
    printf("opens=%u closes=%u loans=%u returns=%u\n", opens, closes, loans, returns);
}
