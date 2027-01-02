// SPDX-License-Identifier: MIT
#include "encoder_internal.h"
#include "bus_host.h"
#include "xiaotai/port/codec.h"
#include "xiaotai_mem_host.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

static xiaotai_h264_config_t config = {320, 240, 240, 15, 30, 400000, 18, 40, false, 0};
static const uint8_t key[] = {0,0,0,1,0x67,1, 0,0,1,0x68,2, 0,0,1,0x65,3};
static const uint8_t delta[] = {0,0,1,0x41,4};
static _Alignas(128) uint8_t pixels[1280 * 960 * 3 / 2];
static const uint8_t *loan;
static uint8_t *buffer;
static bool live, pending, stall, broken, null_stream;
static unsigned closes, force, wait_timeouts, cancel_timeouts;
static bool oversized, direct, reject, overwrite;
static const uint8_t *source = pixels;
static xiaotai_err_t close_err, open_err, result;
static uint32_t size;
static xiaotai_stream_t *const stream = (void *)&live;

static xiaotai_err_t base_open(const xiaotai_stream_config_t *c, xiaotai_stream_t **s, uint32_t *align)
{
    (void)c; (void)s; (void)align;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
static xiaotai_err_t start(const xiaotai_stream_config_t *c, const xiaotai_codec_h264_config_t *o,
                           xiaotai_stream_t **s, uint32_t *in, uint32_t *out)
{
    assert(!live && c->struct_size == sizeof(*c) && o->struct_size == sizeof(*o));
    assert(c->width == config.width && c->height == config.height && o->rows == config.rows);
    assert(c->format == XIAOTAI_FORMAT_YUV420_PAIRED && c->mode == XIAOTAI_CODEC_H264_ENCODE);
    assert(o->fps == 15 && o->key_interval == 30 && o->bitrate_bps == config.bitrate_bps);
    assert(o->min_qp == 18 && o->max_qp == 40 && !o->full_range);
    if (open_err || null_stream) return open_err;
    *s = stream;
    *in = 32;
    *out = 128;
    live = true;
    return XIAOTAI_OK;
}
static xiaotai_err_t submit(xiaotai_stream_t *s, const uint8_t *input, const xiaotai_buffer_t *b,
                            uint32_t idr, uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    assert(s == stream && live && !pending && (input == source) == direct && !((uintptr_t)input % 32));
    assert(b->width == config.width && b->height == config.height && b->timestamp_us == 123456);
    assert(b->stride == b->width * 3 / 2 && b->bytes == b->stride * config.rows && b->capacity == b->bytes);
    assert(!memcmp(input, source, b->bytes));
    assert(capacity == (config.output_capacity ? config.output_capacity : b->width * config.rows / 4));
    assert(!((uintptr_t)output % 128));
    if (reject) return XIAOTAI_ERR_BUSY;
    loan = direct ? NULL : input;
    buffer = output;
    force = idr;
    size = idr ? sizeof key : sizeof delta;
    memcpy(output, idr ? key : delta, size);
    if (broken) output[4] = 0x65; /* IDR before parameter sets */
    pending = true;
    *job = (void *)&pending;
    return XIAOTAI_OK;
}
static xiaotai_err_t ordinary(xiaotai_stream_t *s, const uint8_t *input, const xiaotai_buffer_t *b,
                              const uint8_t *ref, uint8_t *output, uint32_t capacity, xiaotai_job_t **job)
{
    assert(!ref);
    return submit(s, input, b, 0, output, capacity, job);
}
static xiaotai_err_t cancel(xiaotai_job_t *job, uint32_t ms)
{
    assert(job == (void *)&pending && pending && ms < UINT32_MAX && (!loan || loan[0] == 42));
    if (cancel_timeouts) {
        --cancel_timeouts;
        return XIAOTAI_ERR_TIMEOUT;
    }
    if (stall) return XIAOTAI_ERR_TIMEOUT;
    pending = false;
    return XIAOTAI_OK;
}
static xiaotai_err_t collect(xiaotai_job_t *job, uint32_t ms, xiaotai_err_t *status, uint32_t *n)
{
    if (overwrite) {
        pixels[0] = 13;
        overwrite = false;
    }
    if (wait_timeouts) {
        --wait_timeouts;
        return XIAOTAI_ERR_TIMEOUT;
    }
    assert(job == (void *)&pending && pending && ms < UINT32_MAX && (!loan || loan[0] == 42));
    if (stall) return XIAOTAI_ERR_TIMEOUT;
    pending = false;
    *status = result;
    *n = oversized ? UINT32_MAX : size;
    return XIAOTAI_OK;
}
static xiaotai_err_t finish(xiaotai_stream_t *s, uint32_t ms)
{
    assert(s == stream && live && ms < UINT32_MAX);
    ++closes;
    if (pending) return XIAOTAI_ERR_BUSY;
    if (close_err) return close_err;
    live = false;
    return XIAOTAI_OK;
}
static xiaotai_codec_h264_ops_t ops = {
    .base.base.stream = {.open = base_open, .submit = ordinary, .wait = collect, .cancel = cancel, .close = finish},
    .open_h264 = start, .submit_h264 = submit,
};
static xiaotai_chip_cap_t api = {.struct_size = sizeof(api), .major = 1, .minor = 8};
static xiaotai_chip_cap_t cap = {sizeof(cap), XIAOTAI_CHIP_CODEC, 1, 4, 0,
    XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_CONFIG, 5852160, sizeof(ops), &ops};
const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id)
{
    assert(id == XIAOTAI_CHIP_DISCOVERY || id == XIAOTAI_CHIP_CODEC);
    return id == XIAOTAI_CHIP_DISCOVERY ? &api : &cap;
}

static void h264_input(uint32_t minor, uint32_t feature, bool borrow)
{
    config.width = 640;
    config.height = config.rows = 480;
    config.output_capacity = borrow ? 460800 : 0;
    cap.minor = minor;
    cap.features = XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_CONFIG | feature;
    xiaotai_h264_encoder_t *e;
    assert(!xiaotai_h264_open(&config, &e));
    assert(xiaotai_mem_host_outstanding() == (borrow ? 2 : 3));
    cap.features ^= XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT;
    xiaotai_camera_frame_t f = {.width = 640, .height = 480, .rows = 480,
        .format = XIAOTAI_CAMERA_YUV420_PAIRED, .captured_us = 123456, .data = pixels, .size = 460800};
    xiaotai_h264_packet_t p;
    direct = borrow;
    pixels[0] = 42;
    reject = true;
    assert(xiaotai_h264_encode(e, &f, true, &p) == XIAOTAI_ERR_BUSY && !pending && !p.data);
    reject = false;
    overwrite = true;
    assert(!xiaotai_h264_encode(e, &f, true, &p) && p.key && p.data == buffer);
    assert(pixels[0] == 13 && (borrow || loan[0] == 42));
    pixels[0] = 42;
    if (borrow) {
        direct = false;
        f.data = source = pixels + 1;
        pixels[1] = 42;
        xiaotai_mem_host_fail_nth(1);
        assert(xiaotai_h264_encode(e, &f, false, &p) == XIAOTAI_ERR_NO_MEM && !pending);
        assert(!xiaotai_h264_encode(e, &f, false, &p) && !p.key);
        f.data = (const uint8_t *)(UINTPTR_MAX - 31U);
        assert(xiaotai_h264_encode(e, &f, false, &p) == XIAOTAI_ERR_INVALID_SIZE && !pending);
        f.data = source = buffer;
        memset(buffer, 42, f.size);
        assert(!xiaotai_h264_encode(e, &f, false, &p) && loan[0] == 42);
        f.data = source = pixels;
        ++f.size;
        assert(!xiaotai_h264_encode(e, &f, false, &p) && !p.key);
        --f.size;
        assert(xiaotai_mem_host_outstanding() == 3);
        direct = true;
    }
    broken = true;
    assert(xiaotai_h264_encode(e, &f, true, &p) == XIAOTAI_FAIL && !p.data);
    broken = false;
    assert(!xiaotai_h264_encode(e, &f, false, &p) && force && p.key);
    wait_timeouts = cancel_timeouts = 1;
    assert(xiaotai_h264_encode(e, &f, false, &p) == XIAOTAI_ERR_TIMEOUT && !pending);
    assert(!xiaotai_h264_encode(e, &f, false, &p) && force && p.key);
    stall = overwrite = true;
    assert(xiaotai_h264_encode(e, &f, true, &p) == XIAOTAI_ERR_TIMEOUT && pending && !p.data);
    assert(xiaotai_h264_encode(e, &f, false, &p) == XIAOTAI_ERR_INVALID_STATE);
    assert(xiaotai_h264_finish(e) == XIAOTAI_ERR_BUSY && pending);
    assert(pixels[0] == 13 && (borrow || loan[0] == 42) && buffer[4] == 0x67);
    stall = false;
    assert(!xiaotai_h264_open(&config, &e) && !pending);
    assert(!xiaotai_h264_finish(e) && !xiaotai_mem_host_outstanding());
}

int main(void)
{
    xiaotai_h264_encoder_t *e = NULL;
    assert(xiaotai_h264_available());
    cap.ops_size--;
    assert(xiaotai_h264_open(&config, &e) == XIAOTAI_ERR_INVALID_SIZE && !e);
    cap.ops_size++;
    cap.minor--;
    assert(!xiaotai_h264_available());
    cap.minor++;
    cap.features ^= XIAOTAI_CODEC_H264_ENCODE;
    assert(!xiaotai_h264_available());
    cap.features ^= XIAOTAI_CODEC_H264_ENCODE;
    ops.submit_h264 = NULL;
    assert(!xiaotai_h264_available());
    ops.submit_h264 = submit;
    open_err = XIAOTAI_ERR_BUSY;
    assert(xiaotai_h264_open(&config, &e) == open_err && !e);
    open_err = 0;
    null_stream = true;
    assert(xiaotai_h264_open(&config, &e) == XIAOTAI_FAIL && !e);
    null_stream = false;
    for (int i = 1; i <= 3; i++) {
        xiaotai_mem_host_fail_nth(i);
        assert(xiaotai_h264_open(&config, &e) == XIAOTAI_ERR_NO_MEM && !e);
        assert(!live && !xiaotai_mem_host_outstanding());
    }
    const uint32_t rates[] = {400000, 1200000, 2500000};
    for (unsigned i = 0; i < 3; ++i) {
        config.width = 320U << i;
        config.height = config.rows = 240U << i;
        config.bitrate_bps = rates[i];
        assert(!xiaotai_h264_open(&config, &e) && e);
        xiaotai_camera_frame_t f = {.width = config.width, .height = config.height, .rows = config.rows,
            .format = XIAOTAI_CAMERA_YUV420_PAIRED, .captured_us = 123456, .data = pixels,
            .size = config.width * config.rows * 3U / 2};
        pixels[0] = 42;
        xiaotai_h264_packet_t p;
        assert(!xiaotai_h264_encode(e, &f, true, &p) && force && p.key && p.data == buffer && p.nals.pps == 1);
        assert(!xiaotai_h264_encode(e, &f, false, &p) && !force && !p.key && p.nals.slices == 1);
        broken = true;
        assert(xiaotai_h264_encode(e, &f, true, &p) == XIAOTAI_FAIL && !p.data);
        broken = false;
        result = XIAOTAI_ERR_INVALID_SIZE;
        assert(xiaotai_h264_encode(e, &f, false, &p) == result && force && !p.data);
        result = 0;
        xiaotai_h264_stats_t stats;
        xiaotai_h264_stats(e, &stats);
        assert(stats.frames == 2 && stats.keys == 1 && stats.raw_bytes == 2*f.size && stats.errors == 2);
        /* An invalid unit was discarded and the following job failed.
         * Recovery must persist until a valid IDR actually reaches the caller. */
        assert(!xiaotai_h264_encode(e, &f, false, &p) && force && p.key);
        assert(!xiaotai_h264_encode(e, &f, false, &p) && !force && !p.key);
        oversized = true;
        assert(xiaotai_h264_encode(e, &f, false, &p) == XIAOTAI_ERR_INVALID_SIZE && !p.data);
        oversized = false;
        assert(!xiaotai_h264_encode(e, &f, false, &p) && force && p.key);
        wait_timeouts = cancel_timeouts = 1;
        assert(xiaotai_h264_encode(e, &f, false, &p) == XIAOTAI_ERR_TIMEOUT && !p.data && !force);
        assert(!pending && !wait_timeouts && !cancel_timeouts);
        assert(!xiaotai_h264_encode(e, &f, false, &p) && force && p.key);
        assert(!xiaotai_h264_encode(e, &f, false, &p) && !force && !p.key);
        stall = true;
        assert(xiaotai_h264_encode(e, &f, true, &p) == XIAOTAI_ERR_TIMEOUT && pending);
        pixels[0] = 13;
        assert(xiaotai_h264_finish(e) == XIAOTAI_ERR_BUSY && live && pending);
        stall = false;
        close_err = XIAOTAI_FAIL;
        unsigned before = closes;
        assert(xiaotai_h264_open(&config, &e) == XIAOTAI_ERR_BUSY && !e && live && !pending);
        assert(closes == before + 1 && loan[0] == 42 && buffer[4] == 0x67);
        close_err = 0;
        assert(!xiaotai_h264_open(&config, &e) && e);
        xiaotai_h264_close(e);
        assert(!live && !xiaotai_mem_host_outstanding());
    }
    h264_input(4, XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT, false);
    h264_input(5, XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT, false);
    h264_input(5, XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT, true);
    return 0;
}
