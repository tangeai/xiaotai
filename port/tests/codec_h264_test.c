// SPDX-License-Identifier: MIT
#include "bus_host.h"
#include "xiaotai/port/codec.h"
#include "xiaotai_mem_host.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

static const xiaotai_codec_h264_ops_t *ops;
static const xiaotai_stream_ops_t *io;
static xiaotai_stream_config_t cfg = {sizeof(cfg), 0, XIAOTAI_CODEC_H264_ENCODE,
                                      XIAOTAI_FORMAT_YUV420_PAIRED, 320, 238, 0, 0};
static xiaotai_codec_h264_config_t opt = {sizeof(opt), 240, 15, 3, 400000, 18, 40, 0};
static xiaotai_stream_t *stream;
static _Alignas(128) uint8_t raw[320 * 240 * 3 / 2], coded[262144];
static xiaotai_buffer_t info = {sizeof(info), sizeof(raw), 3456789, sizeof(raw), 480, 0, 0, 320, 238};

static void rejected(xiaotai_err_t expected)
{
    xiaotai_stream_t *s = (void *)&cfg;
    uint32_t in = 7, out = 9;
    assert(ops->open_h264(&cfg, &opt, &s, &in, &out) == expected);
    assert(s == (void *)&cfg && in == 7 && out == 9);
}

static void frame(unsigned force, bool key)
{
    xiaotai_job_t *job = NULL;
    if (force) assert(!ops->submit_h264(stream, raw, &info, force, coded, sizeof coded, &job));
    else assert(!io->submit(stream, raw, &info, NULL, coded, sizeof coded, &job));
    xiaotai_job_t *other = NULL;
    assert(ops->submit_h264(stream, raw, &info, 1, coded, sizeof coded, &other) == XIAOTAI_ERR_BUSY && !other);
    xiaotai_err_t result;
    uint32_t n;
    assert(job && !io->wait(job, 0, &result, &n) && !result && n && n <= sizeof coded);
    bool sps = false, pps = false, slice = false;
    for (uint32_t i = 0; i + 3 < n; ++i) {
        if (coded[i] || coded[i + 1] || coded[i + 2] != 1) continue;
        unsigned type = coded[i + 3] & 31;
        if (type == 7) sps = true;
        if (type == 8) pps = sps;
        if (type == 1 || type == 5) {
            assert(key ? (type == 5 && pps) : type == 1);
            slice = true;
        }
    }
    assert(slice);
}

#ifdef TEST_H264_IDF
void test_device(const xiaotai_codec_h264_ops_t *, const xiaotai_stream_config_t *,
                 const xiaotai_codec_h264_config_t *);
#endif

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    const uint32_t bits = XIAOTAI_CODEC_H264_ENCODE | XIAOTAI_CODEC_H264_CONFIG;
    assert(cap && cap->minor >= 4 && (cap->features & bits) == bits && cap->ops_size >= sizeof(*ops));
    assert(!(cap->features & XIAOTAI_CODEC_H264_INPUT_DONE_ON_SUBMIT));
    assert(!(cap->features & XIAOTAI_CODEC_JPEG_INPUT_DONE_ON_SUBMIT));
    assert(cap->limit >= 1920U * 2032 * 3 / 2);
    ops = cap->ops;
    io = &ops->base.base.stream;
    assert(ops->open_h264 && ops->submit_h264 && io->open && io->submit && io->wait && io->cancel && io->close);
    uint32_t in, out;
    if (ops->base.open_aec) {
        xiaotai_stream_config_t audio = {sizeof(audio), 0, XIAOTAI_CODEC_AEC, XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 1};
        assert(!io->open(&audio, &stream, &in));
        xiaotai_job_t *token = (void *)&info;
        assert(ops->submit_h264(stream, raw, &info, 0, coded, sizeof coded, &token) == XIAOTAI_ERR_INVALID_STATE);
        assert(token == (void *)&info && !io->close(stream, 0));
    }
    opt.rows = 236;
    rejected(XIAOTAI_ERR_INVALID_ARG);
    opt.rows = UINT32_MAX - 1;
    rejected(XIAOTAI_ERR_INVALID_SIZE);
    opt.rows = 240;
    opt.struct_size--;
    rejected(XIAOTAI_ERR_INVALID_SIZE);
    opt.struct_size++;
    opt.max_qp = 52;
    rejected(XIAOTAI_ERR_INVALID_ARG);
    opt.max_qp = 40;
    opt.full_range = 1;
    rejected(XIAOTAI_ERR_NOT_SUPPORTED);
    opt.full_range = 0;
    xiaotai_mem_host_fail_nth(1);
    rejected(XIAOTAI_ERR_NO_MEM);
    assert(!xiaotai_mem_host_outstanding());
#ifdef TEST_H264_IDF
    test_device(ops, &cfg, &opt);
#else
    opt.bitrate_bps = 1500;
    rejected(XIAOTAI_ERR_NOT_SUPPORTED);
    opt.bitrate_bps = 1000001000U; /* whole kbit/s, independently above the limit */
    rejected(XIAOTAI_ERR_NOT_SUPPORTED);
    opt.bitrate_bps = 400000;
    opt.fps = 256;
    rejected(XIAOTAI_ERR_NOT_SUPPORTED);
    opt.fps = 15;
#endif
    memset(raw, 128, sizeof raw);
    assert(!ops->open_h264(&cfg, &opt, &stream, &in, &out));
    assert(in > 1 && !(in & (in - 1)) && out > 1 && !(out & (out - 1)));
    rejected(XIAOTAI_ERR_BUSY);
    opt.key_interval = 1; /* the stream owns its original config */
    xiaotai_job_t *job = NULL;
    info.bytes--;
    assert(ops->submit_h264(stream, raw, &info, 0, coded, 128, &job) == XIAOTAI_ERR_INVALID_SIZE);
    info.bytes++;
    info.stride--;
    assert(ops->submit_h264(stream, raw, &info, 0, coded, 128, &job) == XIAOTAI_ERR_INVALID_ARG);
    info.stride++;
    assert(io->submit(stream, raw, &info, raw, coded, 128, &job) == XIAOTAI_ERR_INVALID_ARG);
    for (unsigned i = 0; i < 9; i++) {
        assert(ops->submit_h264(stream, raw+1, &info, 1, coded, 128, &job) == XIAOTAI_ERR_INVALID_ARG);
        assert(ops->submit_h264(stream, raw, &info, 1, coded+1, 128, &job) == XIAOTAI_ERR_INVALID_ARG);
        assert(ops->submit_h264(stream, raw, &info, 1, coded, 127, &job) == XIAOTAI_ERR_INVALID_SIZE);
        assert(ops->submit_h264(stream, raw, &info, 1, raw, 128, &job) == XIAOTAI_ERR_INVALID_ARG);
        assert(ops->submit_h264(stream, raw, &info, 2, coded, 128, &job) == XIAOTAI_ERR_INVALID_ARG && !job);
        frame(i == 5, i == 0 || i == 3 || i == 5 || i == 8);
    }
    assert(!ops->submit_h264(stream, raw, &info, 0, coded, sizeof coded, &job));
    assert(!io->cancel(job, 0));
    frame(0, true);
    frame(0, false);
    for (size_t i = 0; i < sizeof raw; ++i) raw[i] = (uint8_t)(i * 37U);
    assert(!ops->submit_h264(stream, raw, &info, 1, coded, 128, &job));
    xiaotai_err_t result;
    uint32_t n;
    assert(!io->wait(job, 0, &result, &n) && result == XIAOTAI_ERR_INVALID_SIZE && !n);
    frame(0, true);
    assert(!ops->submit_h264(stream, raw, &info, 0, coded, sizeof coded, &job));
    assert(io->close(stream, 0) == XIAOTAI_ERR_BUSY);
    assert(!io->wait(job, 0, &result, &n) && !result);
    assert(ops->submit_h264(stream, raw, &info, 0, coded, sizeof coded, &job) == XIAOTAI_ERR_INVALID_STATE);
    assert(!io->close(stream, 0));
    assert(!ops->open_h264(&cfg, &opt, &stream, &in, &out));
    for (int i = 0; i < 3; ++i) frame(0, true);
    assert(!io->close(stream, 0));
    cfg.width = 1920;
    cfg.height = opt.rows = 2032;
    assert(!ops->open_h264(&cfg, &opt, &stream, &in, &out));
    /* Exercise a real payload above the 2 MiB JPEG/AEC ceiling. */
    const uint32_t bytes = cfg.width * opt.rows / 2 * 3;
    uint8_t *large = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, 128, bytes);
    assert(large);
    memset(large, 128, bytes);
    info.width = cfg.width;
    info.height = cfg.height;
    info.stride = cfg.width / 2 * 3;
    info.bytes = info.capacity = bytes;
    assert(!ops->submit_h264(stream, large, &info, 0, coded, sizeof coded, &job));
    assert(!io->wait(job, 0, &result, &n) && !result && n);
    xiaotai_mem_free(large);
    assert(!io->close(stream, 0) && !xiaotai_mem_host_outstanding());
    return 0;
}
