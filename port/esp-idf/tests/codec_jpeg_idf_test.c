// SPDX-License-Identifier: MIT
#include "esp_jpeg_enc.h"
#include <assert.h>
#include "xiaotai_mem_host.h"
#include <string.h>

static _Alignas(16) uint8_t staging[512];
static bool allocated, fail_alloc, live;
static jpeg_error_t opening, processing, closing;
static unsigned quality;
void *jpeg_calloc_align(size_t n, int align)
{
    assert(!allocated && n == sizeof staging && align == 16);
    if (fail_alloc) return NULL;
    allocated = true;
    return staging;
}
void jpeg_free_align(void *p)
{
    assert(allocated && p == staging);
    allocated = false;
}
jpeg_error_t jpeg_enc_open(jpeg_enc_config_t *c, jpeg_enc_handle_t *out)
{
    assert(allocated && !live && c->width == 16 && c->height == 16);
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

#include "codec_jpeg_test.h"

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
    assert(!both->open_aec(&cfg, &a, &audio, &alignment, &samples));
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
    assert(!all->open_h264(&vc, &options, &encoder, &in, &out));
    vc.mode = XIAOTAI_CODEC_JPEG_ENCODE;
    vc.format = XIAOTAI_FORMAT_YUYV;
    assert(all->base.base.open_jpeg(&vc, 75, &stream, &in) == XIAOTAI_ERR_INVALID_SIZE);
#endif
    exercise();
#ifdef BUS_CODEC_H264
    assert(!all->base.base.stream.close(encoder, 0));
#endif
#ifdef BUS_CODEC_AEC
    assert(!both->base.stream.close(audio, 0));
#endif
    assert(!live && !allocated && quality == 85);
    fail_alloc = true;
    rejected(85, XIAOTAI_ERR_NO_MEM);
    fail_alloc = false;
    opening = JPEG_ERR_UNSUPPORT_FMT;
    rejected(85, XIAOTAI_ERR_NOT_SUPPORTED);
    assert(!live && !allocated);
    opening = JPEG_ERR_OK;
    uint32_t align;
    assert(ops->open_jpeg(&config, 100, &stream, &align) == XIAOTAI_OK && quality == 100);
    processing = JPEG_ERR_INVALID_PARAM;
    encode(sizeof output, XIAOTAI_ERR_INVALID_ARG);
    processing = JPEG_ERR_FAIL;
    encode(sizeof output, XIAOTAI_FAIL);
    closing = JPEG_ERR_FAIL;
    assert(ops->stream.close(stream, 0) == XIAOTAI_FAIL && live && allocated);
    xiaotai_job_t *job = NULL;
    assert(ops->stream.submit(stream, storage + 1, &info, NULL, output, sizeof output, &job)
           == XIAOTAI_ERR_INVALID_STATE && !job);
    closing = JPEG_ERR_OK;
    assert(ops->stream.close(stream, 0) == XIAOTAI_OK && !live && !allocated);
    assert(xiaotai_mem_host_outstanding() == 0);
    return 0;
}
