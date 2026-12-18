// SPDX-License-Identifier: MIT
/* xiaotai/drivers/echo_canceller.h over espressif/esp-sr's AEC (esp_aec.h):
 * one microphone, one reference, one output, full-duplex mode. esp-sr wants
 * its three buffers 16-byte aligned, so the canceller keeps its own. */
#include "xiaotai/drivers/echo_canceller.h"

#include <string.h>

#include "esp_aec.h"
#include "esp_heap_caps.h"
#include "xiaotai/port/mem.h"

struct xiaotai_echo_canceller {
    aec_handle_t *aec;
    size_t chunk;
    int16_t *pcm[3]; /* mic, reference, out */
};

bool xiaotai_echo_canceller_available(void) { return true; }

void xiaotai_echo_canceller_destroy(xiaotai_echo_canceller_t *c)
{
    if (!c) return;
    for (unsigned i = 0; i < 3; ++i) xiaotai_mem_free(c->pcm[i]);
    if (c->aec) aec_destroy(c->aec);
    xiaotai_mem_free(c);
}

xiaotai_err_t xiaotai_echo_canceller_create(const xiaotai_echo_canceller_config_t *config,
                                            xiaotai_echo_canceller_t **out)
{
    if (!config || !out || config->rate_hz != 16000U || config->filter_length > 8U || config->suppression > 2U)
        return XIAOTAI_ERR_INVALID_ARG;
    *out = NULL;
    xiaotai_echo_canceller_t *c = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1, sizeof *c);
    if (!c) return XIAOTAI_ERR_NO_MEM;
    aec_config_t aec = {
        .mic_num = 1, .ref_num = 1, .out_num = 1,
        .filter_length = config->filter_length ? config->filter_length : 4,
        .sample_rate = (int)config->rate_hz,
        .caps = MALLOC_CAP_8BIT | (xiaotai_mem_has_external() ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL),
        .mode = config->high_performance ? AEC_MODE_FD_HIGH_PERF : AEC_MODE_FD_LOW_COST,
        .nlp_level = config->suppression == 0   ? AEC_NLP_LEVEL_NORMAL
                     : config->suppression == 1 ? AEC_NLP_LEVEL_AGGR
                                                : AEC_NLP_LEVEL_VERYAGGR,
    };
    c->aec = aec_create_from_config(&aec);
    const int chunk = c->aec ? aec_get_chunksize(c->aec) : 0;
    if (chunk <= 0) {
        const bool made = c->aec != NULL;
        xiaotai_echo_canceller_destroy(c);
        return made ? XIAOTAI_ERR_NOT_SUPPORTED : XIAOTAI_ERR_NO_MEM;
    }
    c->chunk = (size_t)chunk;
    for (unsigned i = 0; i < 3; ++i) {
        c->pcm[i] = xiaotai_mem_aligned(XIAOTAI_MEM_BULK, 16, c->chunk * sizeof(int16_t));
        if (!c->pcm[i]) {
            xiaotai_echo_canceller_destroy(c);
            return XIAOTAI_ERR_NO_MEM;
        }
    }
    *out = c;
    return XIAOTAI_OK;
}

size_t xiaotai_echo_canceller_chunk(const xiaotai_echo_canceller_t *c) { return c ? c->chunk : 0U; }

xiaotai_err_t xiaotai_echo_canceller_process(xiaotai_echo_canceller_t *c, const int16_t *mic,
                                             const int16_t *reference, int16_t *out)
{
    if (!c || !mic || !reference || !out) return XIAOTAI_ERR_INVALID_ARG;
    const size_t bytes = c->chunk * sizeof(int16_t);
    memcpy(c->pcm[0], mic, bytes);
    memcpy(c->pcm[1], reference, bytes);
    aec_process(c->aec, c->pcm[0], c->pcm[1], c->pcm[2]);
    memcpy(out, c->pcm[2], bytes);
    return XIAOTAI_OK;
}
