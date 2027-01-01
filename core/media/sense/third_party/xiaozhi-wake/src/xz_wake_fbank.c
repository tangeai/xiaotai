/*
 * xiaozhi-wake — Fixed-point 16 kHz Streaming Mel-FBank Frontend
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#include "xz_wake_fbank.h"
#include "xz_wake_fbank_tables.h"

#include <string.h>

/* Default global CMVN (approx log2 speech Mel energy mean & scale, overridden by .xzwk header) */
static const int16_t kDefaultMeanQ8 = 18 * 256;
static const int16_t kDefaultScaleQ12 = 5120;

static inline int16_t clamp_s16(int32_t v) {
    if (v > 32767)
        return 32767;
    if (v < -32768)
        return -32768;
    return (int16_t)v;
}

static inline int8_t clamp_s8(int32_t v) {
    if (v > 127)
        return 127;
    if (v < -128)
        return -128;
    return (int8_t)v;
}

/* Exact fixed-point log2(x) in Q8 (returns log2(x) * 256) for uint64_t x >= 1, 0 for x == 0. */
static inline int32_t xz_log2_u64_q8(uint64_t x) {
    if (x == 0)
        return 0;
#if defined(__GNUC__) || defined(__clang__)
    int msb = 63 - __builtin_clzll(x);
#else
    int msb = 0;
    uint64_t t = x;
    while (t >>= 1)
        msb++;
#endif
    uint32_t frac_q10;
    if (msb >= 10) {
        frac_q10 = (uint32_t)((x >> (msb - 10)) & 0x3FFu);
    } else {
        frac_q10 = (uint32_t)((x << (10 - msb)) & 0x3FFu);
    }
    uint32_t idx = frac_q10 >> 4;
    uint32_t rem = frac_q10 & 0x0Fu;
    int32_t y0 = kLog2FracQ8[idx];
    int32_t y1 = kLog2FracQ8[idx + 1];
    int32_t frac_q8 = y0 + (((y1 - y0) * (int32_t)rem + 8) >> 4);
    return (msb << 8) + frac_q8;
}

/* In-place 256-point Radix-2 DIT fixed-point complex FFT (Q15, shifts right by 1 per stage). */
static void xz_fft256_q15(int16_t re[256], int16_t im[256]) {
    const int N = 256;
    int j = 0;
    for (int i = 1; i < N - 1; ++i) {
        int bit = N >> 1;
        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            int16_t tr = re[i];
            re[i] = re[j];
            re[j] = tr;
            int16_t ti = im[i];
            im[i] = im[j];
            im[j] = ti;
        }
    }
    for (int len = 2; len <= N; len <<= 1) {
        int half = len >> 1;
        int step = XZ_WAKE_FBANK_FFT_SIZE / len;
        for (int i = 0; i < N; i += len) {
            int tw_idx = 0;
            for (int k = 0; k < half; ++k) {
                int16_t wr = kFftCosQ15[tw_idx];
                int16_t wi = kFftSinQ15[tw_idx];
                tw_idx += step;

                int idx1 = i + k;
                int idx2 = idx1 + half;
                int32_t u_r = re[idx1], u_i = im[idx1];
                int32_t v_r = re[idx2], v_i = im[idx2];

                int32_t t_r = (v_r * wr - v_i * wi + 16384) >> 15;
                int32_t t_i = (v_r * wi + v_i * wr + 16384) >> 15;

                re[idx1] = (int16_t)((u_r + t_r) >> 1);
                im[idx1] = (int16_t)((u_i + t_i) >> 1);
                re[idx2] = (int16_t)((u_r - t_r) >> 1);
                im[idx2] = (int16_t)((u_i - t_i) >> 1);
            }
        }
    }
}

/* 512-point real FFT via 256-point packed complex FFT using pre-allocated state scratch. */
static void xz_rfft512_power_inplace(int16_t re[256], int16_t im[256], uint32_t power[257]) {
    xz_fft256_q15(re, im);

    int32_t x0 = (re[0] + im[0]) >> 1;
    int32_t x256 = (re[0] - im[0]) >> 1;
    power[0] = (uint32_t)(x0 * x0);
    power[256] = (uint32_t)(x256 * x256);

    int32_t r128 = re[128] >> 1;
    int32_t i128 = (-im[128]) >> 1;
    power[128] = (uint32_t)(r128 * r128 + i128 * i128);

    for (int k = 1; k < 128; ++k) {
        int k2 = 256 - k;
        int32_t ar = (re[k] + re[k2]) >> 1;
        int32_t ai = (im[k] - im[k2]) >> 1;
        int32_t br = (im[k] + im[k2]) >> 1;
        int32_t bi = (re[k2] - re[k]) >> 1;

        int16_t wr = kFftCosQ15[k];
        int16_t wi = kFftSinQ15[k];
        int32_t tr = (br * wr - bi * wi + 16384) >> 15;
        int32_t ti = (br * wi + bi * wr + 16384) >> 15;

        int32_t xr1 = (ar + tr) >> 1;
        int32_t xi1 = (ai + ti) >> 1;
        int32_t xr2 = (ar - tr) >> 1;
        int32_t xi2 = (ti - ai) >> 1;

        power[k] = (uint32_t)(xr1 * xr1 + xi1 * xi1);
        power[k2] = (uint32_t)(xr2 * xr2 + xi2 * xi2);
    }
}

void xz_wake_fbank_init(xz_wake_fbank_t* st, const int16_t* mean_q8, const int16_t* scale_q12) {
    memset(st, 0, sizeof(*st));
    for (int m = 0; m < XZ_WAKE_FBANK_N_MELS; ++m) {
        st->mean_q8[m] = mean_q8 ? mean_q8[m] : kDefaultMeanQ8;
        st->scale_q12[m] = scale_q12 ? scale_q12[m] : kDefaultScaleQ12;
    }
}

void xz_wake_fbank_reset(xz_wake_fbank_t* st) {
    memset(st->overlap, 0, sizeof(st->overlap));
    st->prev_sample = 0;
    st->initialized = 0;
}

void xz_wake_fbank_process_frame(xz_wake_fbank_t* st,
                                 const int16_t pcm160[XZ_WAKE_FBANK_FRAME_SHIFT],
                                 int8_t out_feat[XZ_WAKE_FBANK_N_MELS], int16_t* raw_log2_q8) {
    const int ov_len = XZ_WAKE_FBANK_FRAME_LEN - XZ_WAKE_FBANK_FRAME_SHIFT;

    /* Pass 1: find pre-emphasized peak directly from overlap + pcm160 */
    int32_t max_abs = 0;
    int32_t prev = st->prev_sample;
    for (int i = 0; i < XZ_WAKE_FBANK_FRAME_LEN; ++i) {
        int32_t cur = (i < ov_len) ? st->overlap[i] : pcm160[i - ov_len];
        int32_t y = cur - ((prev * 31785 + 16384) >> 15);
        prev = cur;
        int32_t a = (y < 0) ? -y : y;
        if (a > max_abs)
            max_abs = a;
    }

    int bfp_shift = 0;
    if (max_abs > 0) {
        if (max_abs > 32767) {
            bfp_shift = -1;
        } else {
            int32_t tmp = max_abs;
            while (tmp < 16384 && bfp_shift < 14) {
                tmp <<= 1;
                bfp_shift++;
            }
        }
    }

    /* Pass 2: pre-emphasize + BFP scale + Povey window directly into packed fft_re/fft_im */
    prev = st->prev_sample;
    for (int i = 0; i < XZ_WAKE_FBANK_FRAME_LEN; ++i) {
        int32_t cur = (i < ov_len) ? st->overlap[i] : pcm160[i - ov_len];
        int32_t y = cur - ((prev * 31785 + 16384) >> 15);
        prev = cur;
        int32_t s = (bfp_shift >= 0) ? (y << bfp_shift) : (y >> 1);
        int16_t wv = clamp_s16((s * (int32_t)kPoveyWinQ15[i] + 16384) >> 15);
        if ((i & 1) == 0) {
            st->fft_re[i >> 1] = wv;
        } else {
            st->fft_im[i >> 1] = wv;
        }
    }
    for (int n = XZ_WAKE_FBANK_FRAME_LEN >> 1; n < 256; ++n) {
        st->fft_re[n] = 0;
        st->fft_im[n] = 0;
    }

    /* Update overlap in-place */
    st->prev_sample = st->overlap[XZ_WAKE_FBANK_FRAME_SHIFT - 1];
    memmove(st->overlap, st->overlap + XZ_WAKE_FBANK_FRAME_SHIFT,
            (size_t)(ov_len - XZ_WAKE_FBANK_FRAME_SHIFT) * sizeof(int16_t));
    memcpy(st->overlap + (ov_len - XZ_WAKE_FBANK_FRAME_SHIFT), pcm160,
           (size_t)XZ_WAKE_FBANK_FRAME_SHIFT * sizeof(int16_t));

    xz_rfft512_power_inplace(st->fft_re, st->fft_im, st->power);

    const int32_t log2_comp_q8 = (15 - 2 * bfp_shift) << 8;

    for (int m = 0; m < XZ_WAKE_FBANK_N_MELS; ++m) {
        int start = kMelStartBin[m];
        int len = kMelLen[m];
        const uint16_t* w = &kMelWeightsQ15[kMelOffset[m]];
        uint64_t acc = 0;
        for (int i = 0; i < len; ++i) {
            acc += (uint64_t)st->power[start + i] * (uint64_t)w[i];
        }
        int32_t l2_q8;
        if (acc == 0) {
            l2_q8 = 0;
        } else {
            l2_q8 = xz_log2_u64_q8(acc) + log2_comp_q8;
            if (l2_q8 < 0)
                l2_q8 = 0;
        }
        if (raw_log2_q8) {
            raw_log2_q8[m] = clamp_s16(l2_q8);
        }
        int32_t norm = ((l2_q8 - (int32_t)st->mean_q8[m]) * (int32_t)st->scale_q12[m] + 2048) >> 12;
        out_feat[m] = clamp_s8(norm);
    }
}

#if !defined(ESP_PLATFORM)
int xz_wake_fbank_extract_batch(const int16_t* pcm, int num_samples, const int16_t* mean_q8,
                                const int16_t* scale_q12, int8_t* out_feats,
                                int16_t* out_raw_log2_q8, int max_frames) {
    if (!pcm || num_samples < XZ_WAKE_FBANK_FRAME_SHIFT || !out_feats || max_frames <= 0) {
        return 0;
    }
    xz_wake_fbank_t st;
    xz_wake_fbank_init(&st, mean_q8, scale_q12);

    int n_frames = num_samples / XZ_WAKE_FBANK_FRAME_SHIFT;
    if (n_frames > max_frames)
        n_frames = max_frames;

    for (int t = 0; t < n_frames; ++t) {
        xz_wake_fbank_process_frame(
            &st, pcm + t * XZ_WAKE_FBANK_FRAME_SHIFT, out_feats + t * XZ_WAKE_FBANK_N_MELS,
            out_raw_log2_q8 ? (out_raw_log2_q8 + t * XZ_WAKE_FBANK_N_MELS) : NULL);
    }
    return n_frames;
}
#endif
