// SPDX-License-Identifier: MIT
#include "esp_jpeg_enc.h"
#include "codec_jpeg_internal.h"
#include <limits.h>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <stdio.h>
#include "xiaotai_mem_host.h"
#include <string.h>

static _Alignas(16) uint8_t staging[512];
static _Alignas(16) uint8_t aligned_input[512];
static bool allocated, fail_alloc, live;
static unsigned alloc_count;
static const uint8_t *last_process_input;
static jpeg_error_t opening, processing, closing;
static unsigned quality;
void *jpeg_calloc_align(size_t n, int align)
{
    assert(!allocated && n == sizeof staging && align == 16);
    if (fail_alloc) return NULL;
    allocated = true;
    ++alloc_count;
    return staging;
}
void jpeg_free_align(void *p)
{
    assert(allocated && p == staging);
    allocated = false;
}
jpeg_error_t jpeg_enc_open(jpeg_enc_config_t *c, jpeg_enc_handle_t *out)
{
    assert(!live && c->width == 16 && c->height == 16);
    assert(c->src_type == JPEG_PIXEL_FORMAT_YCbYCr && c->subsampling == JPEG_SUBSAMPLE_420);
    assert(!c->task_enable && c->rotate == JPEG_ROTATE_0D);
    quality = c->quality;
    live = true;
    *out = &live;
    return opening;
}
jpeg_error_t jpeg_enc_process(jpeg_enc_handle_t h, const uint8_t *in, int n, uint8_t *out, int cap, int *size)
{
    assert(live && h == &live && n == 512 && !((uintptr_t)in % 16));
    last_process_input = in;
    for (int i = 0; i < n; ++i) assert(in[i] == (uint8_t)i);
    if (processing) return processing;
    if (cap < 4) return JPEG_ERR_NO_MEM;
    memcpy(out, "\xff\xd8\xff\xd9", 4);
    *size = 4;
    return JPEG_ERR_OK;
}
jpeg_error_t jpeg_enc_close(jpeg_enc_handle_t h)
{
    assert(live && h == &live);
    if (!closing) live = false;
    return closing;
}

#define CODEC_JPEG_EXPECTED_ALIGNMENT 16U
#include "codec_jpeg_test.h"

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); return 1; } } while (0)

int main(void)
{
    xiaotai_mem_host_clear();
#ifdef BUS_CODEC_AEC
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    assert(cap && (cap->features & XIAOTAI_CODEC_AEC_CONFIG) && cap->ops_size >= sizeof(xiaotai_codec_aec_ops_t));
    const xiaotai_codec_aec_ops_t *both = cap->ops;
    xiaotai_stream_config_t cfg = {sizeof(cfg), 0, XIAOTAI_CODEC_AEC, XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 1};
    xiaotai_codec_aec_config_t a = {sizeof(a), 6, 1, 2};
    xiaotai_stream_t *audio;
    uint32_t alignment, samples;
    CHECK(!both->open_aec(&cfg, &a, &audio, &alignment, &samples));
#endif
#ifdef BUS_CODEC_H264
    const xiaotai_chip_cap_t *video = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    assert(video && video->ops_size >= sizeof(xiaotai_codec_h264_ops_t));
    const xiaotai_codec_h264_ops_t *all = video->ops;
    assert(all->open_h264 && all->submit_h264 && all->base.base.open_jpeg);
    const uint32_t bits = XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_CONFIG;
    assert((video->features & bits) == bits);
#ifndef BUS_CODEC_AEC
    assert(!all->base.open_aec && !(video->features & (XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_AEC_CONFIG)));
#endif
    xiaotai_stream_config_t vc = {sizeof(vc), 0, XIAOTAI_CODEC_H264_ENCODE,
                                  XIAOTAI_FORMAT_YUV420_PAIRED, 1280, 960, 0, 0};
    xiaotai_codec_h264_config_t options = {sizeof(options), 960, 15, 30, 2500000, 18, 40, 0};
    xiaotai_stream_t *encoder;
    uint32_t in, out;
    CHECK(!all->open_h264(&vc, &options, &encoder, &in, &out));
    vc.mode = XIAOTAI_CODEC_JPEG_ENCODE;
    vc.format = XIAOTAI_FORMAT_YUYV;
    CHECK(all->base.base.open_jpeg(&vc, 75, &stream, &in) == XIAOTAI_ERR_INVALID_SIZE);
#endif
    exercise();
#ifdef BUS_CODEC_H264
    CHECK(!all->base.base.stream.close(encoder, 0));
#endif
#ifdef BUS_CODEC_AEC
    CHECK(!both->base.stream.close(audio, 0));
#endif
    assert(!live && !allocated && quality == 85);

    /* Failed reservation must leave both outputs and all resources untouched. */
    fail_alloc = true;
    rejected(80, XIAOTAI_ERR_NO_MEM);
    assert(!live && !allocated && !xiaotai_mem_host_outstanding());
    fail_alloc = false;
    alloc_count = 0;
    last_process_input = NULL;
    uint32_t align = 0;
    CHECK(ops->open_jpeg(&config, 80, &stream, &align) == XIAOTAI_OK && align == 16U && allocated);
    for (unsigned i = 0; i < 512; ++i) aligned_input[i] = (uint8_t)i;
    xiaotai_buffer_t packed = {.struct_size = sizeof(packed), .bytes = 512, .capacity = 512,
                               .width = 16, .height = 16, .stride = 32};
    xiaotai_job_t *job = NULL;
    xiaotai_err_t res = XIAOTAI_FAIL;
    uint32_t produced = 0;
    CHECK(ops->stream.submit(stream, aligned_input, &packed, NULL, output, sizeof output, &job) == XIAOTAI_OK && job);
    memset(aligned_input, 0, sizeof aligned_input);
    packed.bytes = 0;
    CHECK(ops->stream.wait(job, 0, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 4U);
    packed.bytes = sizeof aligned_input;
    for (unsigned i = 0; i < sizeof aligned_input; ++i) aligned_input[i] = (uint8_t)i;
    assert(allocated && alloc_count == 1U && last_process_input == aligned_input);

    /* An aligned base still needs packing when rows contain padding. */
    static _Alignas(16) uint8_t padded[16 * 34];
    memcpy(padded, storage + 1, sizeof padded);
    fail_alloc = true;
    job = NULL;
    CHECK(!ops->stream.submit(stream, padded, &info, NULL, output, sizeof output, &job) && job);
    CHECK(!ops->stream.wait(job, 0, &res, &produced) && res == XIAOTAI_OK && produced == 4U);
    assert(allocated && alloc_count == 1U && last_process_input == staging);
    encode(sizeof output, XIAOTAI_OK);
    assert(allocated && alloc_count == 1U && last_process_input == staging);
    /* Subsequent aligned packed input still uses zero-copy fast path without reallocating. */
    job = NULL;
    CHECK(ops->stream.submit(stream, aligned_input, &packed, NULL, output, sizeof output, &job) == XIAOTAI_OK && job);
    CHECK(ops->stream.wait(job, 0, &res, &produced) == XIAOTAI_OK && res == XIAOTAI_OK && produced == 4U);
    assert(alloc_count == 1U && last_process_input == aligned_input);
    CHECK(ops->stream.close(stream, 0) == XIAOTAI_OK && !live && !allocated);

    fail_alloc = false;
    opening = JPEG_ERR_UNSUPPORT_FMT;
    rejected(85, XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!live && !allocated);
    opening = JPEG_ERR_OK;
    CHECK(ops->open_jpeg(&config, 100, &stream, &align) == XIAOTAI_OK && quality == 100 && align == 16U && allocated);
    processing = JPEG_ERR_INVALID_PARAM;
    encode(sizeof output, XIAOTAI_ERR_INVALID_ARG);
    processing = JPEG_ERR_FAIL;
    encode(sizeof output, XIAOTAI_FAIL);
    closing = JPEG_ERR_FAIL;
    CHECK(ops->stream.close(stream, 0) == XIAOTAI_FAIL && live && allocated);
    job = NULL;
    CHECK(ops->stream.submit(stream, storage + 1, &info, NULL, output, sizeof output, &job)
           == XIAOTAI_ERR_INVALID_STATE && !job);
    closing = JPEG_ERR_OK;
    CHECK(ops->stream.close(stream, 0) == XIAOTAI_OK && !live && !allocated);
    assert(xiaotai_mem_host_outstanding() == 0);
    opening = JPEG_ERR_FAIL;
    closing = JPEG_ERR_FAIL;
    rejected(85, XIAOTAI_ERR_INVALID_STATE);
    assert(live && !allocated && !xiaotai_mem_host_outstanding());
    closing = JPEG_ERR_OK;
    CHECK(!jpeg_enc_close(&live));
    CHECK(!codec_jpeg_destroy(NULL));
    jpeg_backend_t *backend = NULL;
    CHECK(codec_jpeg_create(UINT32_MAX, 16, 80, &backend) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(codec_jpeg_create(16, UINT32_MAX, 80, &backend) == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(codec_jpeg_create(32768, 32768, 80, &backend) == XIAOTAI_ERR_INVALID_SIZE);
    opening = processing = JPEG_ERR_OK;
    CHECK(!codec_jpeg_create(16, 16, 80, &backend));
    last_process_input = NULL;
    CHECK(codec_jpeg_process(backend, aligned_input, 32, output, INT_MAX + 1U, &produced)
           == XIAOTAI_ERR_INVALID_SIZE);
    CHECK(codec_jpeg_process(backend, aligned_input, UINT32_MAX, output, sizeof output, &produced)
           == XIAOTAI_ERR_INVALID_SIZE);
    assert(!last_process_input);
    CHECK(!codec_jpeg_destroy(backend) && !xiaotai_mem_host_outstanding());
    return 0;
}
