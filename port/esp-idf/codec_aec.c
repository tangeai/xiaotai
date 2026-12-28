// SPDX-License-Identifier: MIT
#include "codec_aec_internal.h"
#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "xiaotai/port/mem.h"
#include <string.h>

struct aec_backend {
    aec_handle_t *filter;
    uint32_t bytes;
    int16_t *mic, *ref;
};

xiaotai_err_t codec_aec_destroy(aec_backend_t *e)
{
    /* ESP-SR destruction is synchronous and has no failure result. */
    aec_destroy(e->filter);
    xiaotai_mem_free(e->mic);
    xiaotai_mem_free(e->ref);
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}

xiaotai_err_t codec_aec_create(const xiaotai_codec_aec_config_t *a, aec_backend_t **out, uint32_t *samples)
{
    aec_backend_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof(*e));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    aec_config_t cfg = {
        .mic_num = 1, .ref_num = 1, .out_num = 1,
        .filter_length = (int)a->filter_blocks, .sample_rate = 16000,
        .caps = MALLOC_CAP_8BIT | (xiaotai_mem_has_external() ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL),
        .mode = a->high_performance ? AEC_MODE_FD_HIGH_PERF : AEC_MODE_FD_LOW_COST,
        .nlp_level = a->suppression == 0 ? AEC_NLP_LEVEL_NORMAL :
                     a->suppression == 1 ? AEC_NLP_LEVEL_AGGR : AEC_NLP_LEVEL_VERYAGGR,
    };
    e->filter = aec_create_from_config(&cfg);
    if (!e->filter) {
        xiaotai_mem_free(e);
        return XIAOTAI_ERR_NO_MEM;
    }
    int n = aec_get_chunksize(e->filter);
    if (n <= 0 || (uint32_t)n > CODEC_LIMIT / 2) {
        codec_aec_destroy(e);
        return n <= 0 ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_ERR_INVALID_SIZE;
    }
    e->bytes = 2U * (uint32_t)n;
    e->mic = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, AEC_ALIGNMENT, e->bytes);
    e->ref = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, AEC_ALIGNMENT, e->bytes);
    if (!e->mic || !e->ref) {
        codec_aec_destroy(e);
        return XIAOTAI_ERR_NO_MEM;
    }
    *samples = (uint32_t)n;
    *out = e;
    return XIAOTAI_OK;
}

void codec_aec_process(aec_backend_t *e, const uint8_t *mic, const uint8_t *ref, uint8_t *out)
{
    /* SDK inputs are mutable. The caller owns two read-only loans. */
    memcpy(e->mic, mic, e->bytes);
    memcpy(e->ref, ref, e->bytes);
    aec_process(e->filter, e->mic, e->ref, (int16_t *)out);
}
