/*
 * xiaozhi-wake — Fixed-point 16 kHz Streaming Mel-FBank Frontend
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#ifndef XZ_WAKE_FBANK_H_
#define XZ_WAKE_FBANK_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XZ_WAKE_FBANK_SAMPLE_RATE 16000
#define XZ_WAKE_FBANK_FRAME_LEN 400   /* 25 ms */
#define XZ_WAKE_FBANK_FRAME_SHIFT 160 /* 10 ms */
#define XZ_WAKE_FBANK_FFT_SIZE 512
#define XZ_WAKE_FBANK_N_MELS 40

typedef struct {
    int16_t overlap[XZ_WAKE_FBANK_FRAME_LEN - XZ_WAKE_FBANK_FRAME_SHIFT]; /* 240 samples = 480 B */
    int16_t prev_sample;
    int16_t initialized;
    int16_t mean_q8[XZ_WAKE_FBANK_N_MELS];
    int16_t scale_q12[XZ_WAKE_FBANK_N_MELS];
    /* Pre-allocated scratch buffers so xz_wake_fbank_process_frame uses <150 B stack */
    int16_t fft_re[XZ_WAKE_FBANK_FFT_SIZE / 2];
    int16_t fft_im[XZ_WAKE_FBANK_FFT_SIZE / 2];
    uint32_t power[XZ_WAKE_FBANK_FFT_SIZE / 2 + 1];
} xz_wake_fbank_t;

/*
 * Initialize fixed-point FBank extractor.
 * If mean_q8 or scale_q12 is NULL, uses default speech normalization constants.
 */
void xz_wake_fbank_init(xz_wake_fbank_t* st, const int16_t* mean_q8, const int16_t* scale_q12);
void xz_wake_fbank_reset(xz_wake_fbank_t* st);

/*
 * Process 160 samples (10 ms @ 16 kHz) and write 40 normalized int8 FBank bins.
 * Zero floating-point operations, zero dynamic allocations, bit-exact across platforms.
 */
void xz_wake_fbank_process_frame(xz_wake_fbank_t* st,
                                 const int16_t pcm160[XZ_WAKE_FBANK_FRAME_SHIFT],
                                 int8_t out_feat[XZ_WAKE_FBANK_N_MELS], int16_t* raw_log2_q8);

/* Batch helper for offline evaluation / training pipelines. */
int xz_wake_fbank_extract_batch(const int16_t* pcm, int num_samples, const int16_t* mean_q8,
                                const int16_t* scale_q12, int8_t* out_feats,
                                int16_t* out_raw_log2_q8, int max_frames);

#ifdef __cplusplus
}
#endif

#endif /* XZ_WAKE_FBANK_H_ */
