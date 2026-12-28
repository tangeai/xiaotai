// SPDX-License-Identifier: MIT
/* A fallible backend exercises stream cleanup even though ESP-SR destroy is void. */
#include "codec_aec_internal.h"
#include "xiaotai_mem_host.h"
#include <assert.h>

struct aec_backend {
    unsigned attempts;
    uint8_t staging[16];
};

xiaotai_err_t codec_aec_create(const xiaotai_codec_aec_config_t *options, aec_backend_t **out, uint32_t *samples)
{
    assert(options->filter_blocks == 4 && !options->high_performance && !options->suppression);
    *out = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(**out));
    assert(*out);
    *samples = 8;
    return XIAOTAI_OK;
}

void codec_aec_process(aec_backend_t *e, const uint8_t *mic, const uint8_t *ref, uint8_t *out)
{
    e->staging[0] = out[0] = mic[0] - ref[0];
}

xiaotai_err_t codec_aec_destroy(aec_backend_t *e)
{
    assert(e->staging[0] == 5);
    if (!e->attempts++) return XIAOTAI_FAIL;
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}

int main(void)
{
    const xiaotai_codec_aec_ops_t *ops = codec_query()->ops;
    const xiaotai_stream_ops_t *io = &ops->base.stream;
    xiaotai_stream_config_t cfg = {sizeof(cfg), 0, XIAOTAI_CODEC_AEC, XIAOTAI_FORMAT_S16LE, 0, 0, 16000, 1};
    xiaotai_stream_t *s;
    uint32_t alignment;
    assert(!io->open(&cfg, &s, &alignment));
    _Alignas(16) uint8_t pcm[3][16] = {{8}, {3}, {0}};
    xiaotai_buffer_t info = {.struct_size = sizeof(info), .capacity = 16, .bytes = 16};
    xiaotai_job_t *job = NULL;
    assert(!io->submit(s, pcm[0], &info, pcm[1], pcm[2], 16, &job));
    assert(!io->cancel(job, 0));
    assert(io->close(s, 0) == XIAOTAI_FAIL && xiaotai_mem_host_outstanding() == 2);
    assert(io->submit(s, pcm[0], &info, pcm[1], pcm[2], 16, &job) == XIAOTAI_ERR_INVALID_STATE);
    assert(!io->close(s, 0) && !xiaotai_mem_host_outstanding());
    return 0;
}
