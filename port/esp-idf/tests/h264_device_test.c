// SPDX-License-Identifier: MIT
/* Exercise the port's real cache, rollback and teardown decisions at its
 * private device boundary. No SDK headers or SDK symbol replacements. */
#include "h264_device.h"
#include "cache_internal.h"
#include "bus_host.h"
#include "xiaotai_mem_host.h"
#include <assert.h>
#include <string.h>

static bool external = true;
static unsigned line = 64, stops, releases, fail_step;
static bool stop_failed, release_failed, active;
static xiaotai_err_t clean_error, output_clean_error, invalidate_error;
static const uint8_t *cleaned, *cleaned_output;
static uint32_t cleaned_capacity;
static uint8_t *written;
static unsigned malformed;

bool h264_external(void) { return external; }
bool h264_external_address(const void *p) { return external && p; }

static xiaotai_err_t clean(const void *data, uint32_t n)
{
    assert(!written && !cleaned_output);
    if (!cleaned) {
        assert(n == 320 * 240 * 3 / 2 || n == 1920 * 2032 * 3 / 2);
        if (!clean_error) cleaned = data;
        return clean_error;
    }
    if (output_clean_error) {
        cleaned = NULL;
        return output_clean_error;
    }
    cleaned_output = data;
    cleaned_capacity = n;
    return XIAOTAI_OK;
}
static xiaotai_err_t invalidate(void *data, uint32_t n)
{
    assert(data == written && n == 128);
    written = NULL;
    return invalidate_error;
}
const xiaotai_chip_cap_t *bus_cache_query(void)
{
    static const xiaotai_cache_ops_t ops = {clean, invalidate};
    static xiaotai_chip_cap_t cache = CACHE_CAP(64, ops);
    cache.limit = line;
    return &cache;
}

static xiaotai_err_t prepare(h264_device_t *d, const xiaotai_stream_config_t *c,
                              const xiaotai_codec_h264_config_t *a)
{
    assert(!active && !d->encoder && !d->control && a->rows >= c->height);
    if (fail_step == 1) return XIAOTAI_ERR_NO_MEM;
    if (fail_step == 2) return XIAOTAI_OK;
    d->encoder = &active;
    if (fail_step == 3) return XIAOTAI_ERR_INVALID_ARG;
    if (fail_step == 4) return XIAOTAI_OK;
    d->control = &fail_step;
    if (fail_step == 5) return XIAOTAI_ERR_TIMEOUT;
    active = true;
    return XIAOTAI_OK;
}
static xiaotai_err_t encode(h264_device_t *d, const uint8_t *input, const xiaotai_buffer_t *b,
                             bool idr, uint8_t *output, uint32_t capacity, uint32_t *produced)
{
    static const uint8_t key[] = {0,0,0,1,0x67,2, 0,0,1,0x68,3, 0,0,1,0x65,4};
    static const uint8_t delta[] = {0,0,1,0x41,2};
    assert(active && d->encoder == &active && d->control == &fail_step);
    assert(input == cleaned && b->timestamp_us == 3456789 && !written);
    assert(output == cleaned_output && capacity == cleaned_capacity);
    cleaned = cleaned_output = NULL;
    if (capacity == 128) return XIAOTAI_ERR_INVALID_SIZE;
    written = output;
    *produced = idr ? sizeof key : sizeof delta;
    memcpy(output, idr ? key : delta, *produced);
    if (malformed) output[malformed] = 0x41;
    return XIAOTAI_OK;
}
static xiaotai_err_t stop(h264_device_t *d)
{
    assert(active && d->encoder == &active);
    ++stops;
    if (stop_failed) return XIAOTAI_ERR_TIMEOUT;
    active = false;
    return XIAOTAI_OK;
}
static xiaotai_err_t release(h264_device_t *d)
{
    assert(!active && d->encoder == &active);
    ++releases;
    return release_failed ? XIAOTAI_FAIL : XIAOTAI_OK;
}
const h264_device_ops_t idf_h264_device = {prepare, encode, stop, release};

static void expect_job(const xiaotai_codec_h264_ops_t *ops, xiaotai_stream_t *s, xiaotai_err_t expected)
{
    static _Alignas(128) uint8_t raw[320 * 240 * 3 / 2], out[512];
    const xiaotai_buffer_t b = {sizeof(b), sizeof raw, 3456789, sizeof raw, 480, 0, 0, 320, 238};
    xiaotai_job_t *job = NULL;
    assert(!ops->submit_h264(s, raw, &b, 0, out, sizeof out, &job));
    uint32_t n = 37;
    xiaotai_err_t status;
    assert(!ops->base.base.stream.wait(job, 0, &status, &n) && status == expected);
    assert(expected ? !n : (n > 4 && out[4] == 0x67));
}

void test_device(const xiaotai_codec_h264_ops_t *ops, const xiaotai_stream_config_t *c,
                 const xiaotai_codec_h264_config_t *a)
{
    uint32_t in = 9, out = 7;
    xiaotai_stream_t *s = NULL;
    const xiaotai_stream_ops_t *io = &ops->base.base.stream;
    assert(!ops->base.base.open_jpeg);
    for (unsigned i = 0; i < 3; ++i) {
        external = i != 0;
        line = i == 0 ? 64 : i == 1 ? 48 : 256;
        const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
#ifdef BUS_CODEC_AEC
        assert(cap && cap->features == (XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_AEC_CONFIG));
#else
        assert(!cap);
#endif
        assert(ops->open_h264(c, a, &s, &in, &out) == XIAOTAI_ERR_NOT_SUPPORTED);
    }
    line = 64;
    xiaotai_codec_h264_config_t unsupported = *a;
    unsupported.key_interval = 256;
    assert(ops->open_h264(c, &unsupported, &s, &in, &out) == XIAOTAI_ERR_NOT_SUPPORTED);
    unsupported = *a;
    unsupported.fps = 256;
    assert(ops->open_h264(c, &unsupported, &s, &in, &out) == XIAOTAI_ERR_NOT_SUPPORTED);
    const xiaotai_err_t errors[] = {0, XIAOTAI_ERR_NO_MEM, XIAOTAI_FAIL, XIAOTAI_ERR_INVALID_ARG,
                                   XIAOTAI_FAIL, XIAOTAI_ERR_TIMEOUT};
    for (fail_step = 1; fail_step <= 5; ++fail_step) {
        assert(ops->open_h264(c, a, &s, &in, &out) == errors[fail_step]);
        assert(!s && in == 9 && out == 7 && !stops && !xiaotai_mem_host_outstanding());
    }
    assert(releases == 3);
    fail_step = 5;
    release_failed = true;
    assert(ops->open_h264(c, a, &s, &in, &out) == XIAOTAI_ERR_INVALID_STATE);
    fail_step = 0;
    assert(ops->open_h264(c, a, &s, &in, &out) == XIAOTAI_ERR_BUSY && !s);
    release_failed = false;
    assert(!ops->open_h264(c, a, &s, &in, &out) && releases == 6 && in == 16 && out == 128);
    for (malformed = 4; malformed <= 14; malformed += 5) expect_job(ops, s, XIAOTAI_FAIL);
    malformed = 0;
    expect_job(ops, s, XIAOTAI_OK);
    clean_error = XIAOTAI_ERR_TIMEOUT;
    expect_job(ops, s, clean_error);
    clean_error = 0;
    expect_job(ops, s, XIAOTAI_OK);
    output_clean_error = XIAOTAI_ERR_TIMEOUT;
    expect_job(ops, s, output_clean_error);
    output_clean_error = 0;
    expect_job(ops, s, XIAOTAI_OK);
    invalidate_error = XIAOTAI_FAIL;
    expect_job(ops, s, invalidate_error);
    invalidate_error = 0;
    expect_job(ops, s, XIAOTAI_OK);
    stop_failed = true;
    assert(io->close(s, 0) == XIAOTAI_ERR_TIMEOUT && stops == 1 && releases == 6 && active);
    stop_failed = false;
    release_failed = true;
    assert(io->close(s, 0) == XIAOTAI_FAIL && stops == 2 && releases == 7 && !active);
    assert(xiaotai_mem_host_outstanding());
    release_failed = false;
    assert(!io->close(s, 0) && stops == 2 && releases == 8 && !xiaotai_mem_host_outstanding());
}
