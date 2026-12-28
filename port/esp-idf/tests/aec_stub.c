// SPDX-License-Identifier: MIT
#include "esp_aec.h"
#include "esp_heap_caps.h"
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>

static aec_handle_t handle;
static bool live;
int stub_samples = 160;
aec_handle_t *aec_create_from_config(aec_config_t *cfg)
{
    assert(!live && cfg->mic_num == 1 && cfg->ref_num == 1 && cfg->out_num == 1);
    assert(cfg->sample_rate == 16000 && cfg->filter_length == 6);
    assert(cfg->mode == AEC_MODE_FD_HIGH_PERF && cfg->nlp_level == AEC_NLP_LEVEL_VERYAGGR);
    assert(cfg->caps == (MALLOC_CAP_8BIT | MALLOC_CAP_INTERNAL));
    if (stub_samples < 0) return NULL;
    live = true;
    handle.samples = stub_samples;
    return &handle;
}
int aec_get_chunksize(aec_handle_t *h)
{
    assert(live && h == &handle);
    return h->samples;
}
void aec_process(aec_handle_t *h, int16_t *mic, int16_t *ref, int16_t *out)
{
    assert(live && h == &handle && !(((uintptr_t)mic | (uintptr_t)ref | (uintptr_t)out) % 16));
    for (int i = 0; i < h->samples; ++i) out[i] = mic[i] - ref[i];
    mic[0] = ref[0] = 0;
}
void aec_destroy(aec_handle_t *h)
{
    assert(live && h == &handle);
    live = false;
}
