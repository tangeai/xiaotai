// SPDX-License-Identifier: MIT
/* Host reference model: normalized LMS, seeded for a direct loopback.
 * It exercises the negotiated tail and controls without emulating ESP-SR. */
#include "codec_aec_internal.h"
#include "xiaotai/port/mem.h"

enum { SAMPLES = 512 };
struct aec_backend {
    uint32_t taps, cursor;
    float step, threshold;
    double energy;
    float data[]; /* weights followed by circular reference history */
};

xiaotai_err_t codec_aec_create(const xiaotai_codec_aec_config_t *a, aec_backend_t **out, uint32_t *samples)
{
    uint32_t taps = SAMPLES * a->filter_blocks;
    aec_backend_t *e = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, 1, sizeof(*e) + 2 * taps * sizeof(float));
    if (!e) return XIAOTAI_ERR_NO_MEM;
    e->taps = taps;
    e->data[0] = 1;
    e->step = a->high_performance ? 0.5f : 0.25f;
    e->threshold = 0.05f * a->suppression;
    *samples = SAMPLES;
    *out = e;
    return XIAOTAI_OK;
}

void codec_aec_process(aec_backend_t *e, const uint8_t *mic, const uint8_t *ref, uint8_t *out)
{
    float *history = e->data + e->taps;
    for (unsigned i = 0; i < 2 * SAMPLES; i += 2) {
        float x = (int16_t)(ref[i] | ref[i + 1] << 8);
        float y = (int16_t)(mic[i] | mic[i + 1] << 8);
        e->cursor = e->cursor ? e->cursor - 1 : e->taps - 1;
        float old = history[e->cursor];
        history[e->cursor] = x;
        e->energy += (double)x * x - (double)old * old;
        if (e->energy < 0) e->energy = 0;
        float echo = 0;
        for (uint32_t k = 0; k < e->taps; ++k)
            echo += e->data[k] * history[(e->cursor + k) % e->taps];
        float error = y - echo;
        float gain = (float)(e->step * error / (65536.0 + e->energy));
        for (uint32_t k = 0; k < e->taps; ++k)
            e->data[k] += gain * history[(e->cursor + k) % e->taps];
        if (error * error < e->threshold * echo * echo) error = 0;
        int16_t clean = error > 32767 ? 32767 : error < -32768 ? -32768 : (int16_t)error;
        out[i] = (uint8_t)clean;
        out[i + 1] = (uint8_t)((uint16_t)clean >> 8);
    }
}

xiaotai_err_t codec_aec_destroy(aec_backend_t *e)
{
    xiaotai_mem_free(e);
    return XIAOTAI_OK;
}
