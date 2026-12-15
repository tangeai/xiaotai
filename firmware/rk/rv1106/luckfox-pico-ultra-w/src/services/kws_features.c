/*
 * Portable v9.3 feature extraction / MultiProto scoring.
 * Front-end and head formula adapted from Voicute (MIT, Copyright 2026).
 * See third_party/voicute-kws/ for license and source revisions.
 * The optional model and head weights must be supplied separately.
 */
#include "kws_features.h"

#include <math.h>
#include <string.h>

#include "../../third_party/voicute-kws/mel_filterbank.h"
#include "../../assets/kws/head.h"

#define KWS_FEATURE_MAGIC UINT32_C(0x4b575339)

typedef char kws_mel_shape_check[(MEL_NFFT == 512 && MEL_HOP == 160 &&
                                MEL_NFREQ == 257 && MEL_NBINS == 32) ? 1 : -1];
typedef char kws_head_shape_check[(KWS_HEAD_D == KWS_FEATURE_OUTPUT_SIZE &&
                                 KWS_HEAD_K == 5) ? 1 : -1];

int kws_features_init(kws_features_t *w)
{
    unsigned i, m;
    if (!w) return -1;
    memset(w, 0, sizeof(*w));
    for (i = 0; i < 512; ++i) {
        unsigned bits = i, reverse = 0, b;
        for (b = 0; b < 9; ++b) {
            reverse = (reverse << 1) | (bits & 1u);
            bits >>= 1;
        }
        w->reversed[i] = (uint16_t)reverse;
    }
    for (i = 0; i < 256; ++i) {
        double a = -6.283185307179586476925286766559 * (double)i / 512.0;
        w->twiddle_real[i] = (float)cos(a);
        w->twiddle_imag[i] = (float)sin(a);
    }
    for (m = 0; m < KWS_FEATURE_MELS; ++m) {
        unsigned first = 0, end = 257;
        while (first < 257 && MEL_W[first][m] == 0.0f) ++first;
        while (end > first && MEL_W[end - 1][m] == 0.0f) --end;
        w->first_bin[m] = (uint16_t)first;
        w->end_bin[m] = (uint16_t)end;
    }
    w->initialized = KWS_FEATURE_MAGIC;
    return 0;
}

/* Unscaled 512-point radix-2 FFT. Inputs are stored in bit-reversed order.
 * Twiddle factors are indexed directly (no cumulative twiddle drift). */
static void fft512(kws_features_t *w, const int16_t *frame)
{
    unsigned i, length;
    for (i = 0; i < 512; ++i) {
        unsigned dst = w->reversed[i];
        w->real[dst] = (float)frame[i] * MEL_WINDOW[i];
        w->imag[dst] = 0.0f;
    }
    for (length = 2; length <= 512; length <<= 1) {
        unsigned half = length / 2, step = 512 / length, base;
        for (base = 0; base < 512; base += length) {
            unsigned j;
            for (j = 0; j < half; ++j) {
                unsigned a = base + j, b = a + half, k = j * step;
                float re = w->twiddle_real[k] * w->real[b] -
                           w->twiddle_imag[k] * w->imag[b];
                float im = w->twiddle_real[k] * w->imag[b] +
                           w->twiddle_imag[k] * w->real[b];
                float ar = w->real[a], ai = w->imag[a];
                w->real[a] = ar + re;
                w->imag[a] = ai + im;
                w->real[b] = ar - re;
                w->imag[b] = ai - im;
            }
        }
    }
}

int kws_features_extract(kws_features_t *w,
                         const int16_t *pcm, size_t pcm_samples,
                         int8_t *input, size_t input_size)
{
    unsigned t, m, k, i;
    float global_max = -1e30f, floor_db;
    if (!w || !pcm || !input || pcm_samples != KWS_FEATURE_PCM_SAMPLES ||
        input_size != KWS_FEATURE_INPUT_SIZE ||
        w->initialized != KWS_FEATURE_MAGIC) return -1;

    for (t = 0; t < KWS_FEATURE_FRAMES; ++t) {
        fft512(w, pcm + t * MEL_HOP);
        for (k = 0; k < 257; ++k)
            w->power[k] = w->real[k] * w->real[k] + w->imag[k] * w->imag[k];
        for (m = 0; m < KWS_FEATURE_MELS; ++m) {
            float sum = 0.0f, db;
            for (k = w->first_bin[m]; k < w->end_bin[m]; ++k)
                sum += w->power[k] * MEL_W[k][m];
            db = 10.0f * log10f(sum < 1e-10f ? 1e-10f : sum);
            w->float_mel[t * KWS_FEATURE_MELS + m] = db;
            if (db > global_max) global_max = db;
        }
    }
    floor_db = global_max - 80.0f;
    for (i = 0; i < KWS_FEATURE_INPUT_SIZE; ++i) {
        float v = w->float_mel[i];
        long q;
        if (v < floor_db) v = floor_db;
        v = v / 10.0f + 2.0f;
        q = lrintf(v / KWS_FEATURE_INPUT_SCALE) + KWS_FEATURE_INPUT_ZERO;
        if (q < -128) q = -128;
        if (q > 127) q = 127;
        input[i] = (int8_t)q;
    }
    return 0;
}

int kws_features_score(const int8_t *output, size_t output_size,
                       float *probability)
{
    float feat[KWS_FEATURE_OUTPUT_SIZE], norm = 0.0f, logit = KWS_FC_B;
    unsigned i, k;
    if (!output || !probability || output_size != KWS_FEATURE_OUTPUT_SIZE)
        return -1;
    for (i = 0; i < KWS_FEATURE_OUTPUT_SIZE; ++i) {
        feat[i] = ((float)output[i] - KWS_FEATURE_OUTPUT_ZERO) *
                  KWS_FEATURE_OUTPUT_SCALE;
        norm += feat[i] * feat[i];
    }
    norm = sqrtf(norm) + 1e-12f;
    for (i = 0; i < KWS_FEATURE_OUTPUT_SIZE; ++i) feat[i] /= norm;
    for (k = 0; k < KWS_HEAD_K; ++k) {
        float similarity = 0.0f;
        for (i = 0; i < KWS_FEATURE_OUTPUT_SIZE; ++i)
            similarity += feat[i] * KWS_PROTO_NORM[k][i];
        logit += KWS_FC_W[k] * (similarity / KWS_ABS_TEMP);
    }
    *probability = 1.0f / (1.0f + expf(-logit));
    return 0;
}
