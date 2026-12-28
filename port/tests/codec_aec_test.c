// SPDX-License-Identifier: MIT
#include "xiaotai/port/codec.h"
#include "xiaotai_mem_host.h"
#include <assert.h>

extern const xiaotai_chip_cap_t *xiaotai_chip_query(uint32_t id);

int main(void)
{
    const xiaotai_chip_cap_t *cap = xiaotai_chip_query(XIAOTAI_CHIP_CODEC);
    assert(cap && cap->minor >= 3 && cap->ops_size >= sizeof(xiaotai_codec_aec_ops_t));
    const uint32_t bits = XIAOTAI_CODEC_AEC | XIAOTAI_CODEC_AEC_CONFIG;
    assert((cap->features & bits) == bits);
    const xiaotai_codec_aec_ops_t *ops = cap->ops;
    const xiaotai_stream_ops_t *io = &ops->base.stream;
    xiaotai_stream_config_t cfg = {sizeof(cfg), 0, XIAOTAI_CODEC_AEC, XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 1};
    xiaotai_codec_aec_config_t a = {sizeof(a), 0, 1, 2};
    uint32_t align = 77, samples = 55;
    xiaotai_stream_t *s = NULL;
    assert(ops->open_aec(&cfg, &a, &s, &align, &samples) == XIAOTAI_ERR_INVALID_ARG);
    a.filter_blocks = 6;
    a.high_performance = 2;
    assert(ops->open_aec(&cfg, &a, &s, &align, &samples) == XIAOTAI_ERR_INVALID_ARG);
    a.high_performance = 1;
    cfg.channels = 2;
    assert(ops->open_aec(&cfg, &a, &s, &align, &samples) == XIAOTAI_ERR_NOT_SUPPORTED);
    cfg.channels = 1;
    xiaotai_mem_host_fail_nth(1);
    assert(ops->open_aec(&cfg, &a, &s, &align, &samples) == XIAOTAI_ERR_NO_MEM);
#ifdef TEST_AEC_IDF
    extern int stub_samples;
    stub_samples = -1;
    assert(ops->open_aec(&cfg, &a, &s, &align, &samples) == XIAOTAI_ERR_NO_MEM);
    stub_samples = 0;
    assert(ops->open_aec(&cfg, &a, &s, &align, &samples) == XIAOTAI_ERR_NOT_SUPPORTED);
    stub_samples = INT32_MAX;
    assert(ops->open_aec(&cfg, &a, &s, &align, &samples) == XIAOTAI_ERR_INVALID_SIZE);
    stub_samples = 160;
    for (unsigned i = 2; i <= 4; ++i) {
        xiaotai_mem_host_fail_nth(i);
        assert(ops->open_aec(&cfg, &a, &s, &align, &samples) == XIAOTAI_ERR_NO_MEM);
        assert(!xiaotai_mem_host_outstanding());
    }
    assert(!ops->base.open_jpeg);
#endif
    assert(!s && align == 77 && samples == 55);
    assert(!ops->open_aec(&cfg, &a, &s, &align, &samples));
    assert(s && align == 16 && samples && samples <= 512);
    _Alignas(16) int16_t pcm[3][512] = {{120}, {20}, {0}};
    uint8_t *mic = (void *)pcm[0], *ref = (void *)pcm[1], *out = (void *)pcm[2];
    uint32_t n = 2 * samples;
    xiaotai_buffer_t b = {.struct_size = sizeof(b), .capacity = n, .bytes = n};
    xiaotai_job_t *job = NULL;
    assert(io->submit(s, mic, &b, NULL, out, n, &job) == XIAOTAI_ERR_INVALID_ARG);
    assert(io->submit(s, mic, &b, ref, mic, n, &job) == XIAOTAI_ERR_INVALID_ARG);
    assert(io->submit(s, mic, &b, ref, out, n - 1, &job) == XIAOTAI_ERR_INVALID_SIZE);
    b.bytes--;
    assert(io->submit(s, mic, &b, ref, out, n, &job) == XIAOTAI_ERR_INVALID_SIZE && !job);
    b.bytes++;
    assert(!io->submit(s, mic, &b, ref, out, n, &job));
    xiaotai_err_t result;
    uint32_t produced;
    assert(!io->wait(job, 0, &result, &produced) && !result && produced == n);
    assert(pcm[2][0] == 100 && pcm[0][0] == 120 && pcm[1][0] == 20);
#ifdef TEST_AEC_IDF
    assert(samples == 160);
#endif
    assert(!io->submit(s, mic, &b, ref, out, n, &job));
    assert(io->close(s, 0) == XIAOTAI_ERR_BUSY);
    assert(xiaotai_mem_host_outstanding() > 0);
    assert(!io->cancel(job, 0));
    assert(io->submit(s, mic, &b, ref, out, n, &job) == XIAOTAI_ERR_INVALID_STATE);
    assert(!io->close(s, 0));
    assert(!xiaotai_mem_host_outstanding());
    return 0;
}
