/*
 * xiaozhi-wake — Ultra-lightweight Zero-Shot Multi-Head Streaming Wake-Word Engine
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#ifndef XZ_WAKE_FORMAT_H_
#define XZ_WAKE_FORMAT_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define XZ_WAKE_MAGIC 0x4B575A58u /* "XZWK" little-endian */
#define XZ_WAKE_FORMAT_VERSION 1u
#define XZ_WAKE_MAX_BLOCKS 16u
#define XZ_WAKE_N_MELS 40u
#define XZ_WAKE_MAX_HEADS 8u
#define XZ_WAKE_MAX_VOCAB_SIZE 512u

/* Model mode flags */
#define XZ_WAKE_FLAG_CUSTOM_HEAD (1u << 0) /* Direct per-keyword classifier (vs open-vocab CTC) */
#define XZ_WAKE_FLAG_HAS_FUZZY (1u << 1)   /* Recommends dialect fuzzy decoding */

/* Head acoustic unit granularity */
#define XZ_WAKE_GRAN_SYLLABLE 0u /* Whole syllable / mora (e.g. ZH 406, JA) */
#define XZ_WAKE_GRAN_PHONEME 1u  /* Phoneme-level (e.g. EN ARPAbet 40, Universal IPA) */

/*
 * Descriptor for one decoupled acoustic output head inside a Multi-Head CTC model.
 * Enables arbitrary 1..XZ_WAKE_MAX_HEADS language heads (e.g., ZH syllable + EN phoneme + JA + IPA)
 * without hardcoding vocabulary boundaries inside the decoder.
 */
typedef struct {
    char lang[8];          /* Short ISO/tag name: "zh", "en", "ja", "ipa", etc. */
    uint16_t start_id;     /* First non-blank token ID belonging to this head (inclusive) */
    uint16_t end_id;       /* Last non-blank token ID belonging to this head (exclusive) */
    uint16_t blank_id;     /* Dedicated CTC blank token ID for this head */
    uint8_t granularity;   /* XZ_WAKE_GRAN_SYLLABLE or XZ_WAKE_GRAN_PHONEME */
    uint8_t max_blank_gap; /* Max consecutive blank frames between tokens in this head */
    uint8_t min_nb;        /* Min non-blank speech frames in 1.0s window (for long/phoneme words) */
    uint8_t max_dur_mul;   /* Max duration frames = clamp(N * max_dur_mul, min_dur, max_dur_cap) */
    uint8_t min_dur;       /* Minimum max_dur floor in 40ms frames */
    uint8_t max_dur_cap;   /* Upper cap on keyword span in 40ms frames */
    float nb_blank_thr;    /* Non-blank activity gate threshold on log P(head_blank) */
    float min_token_floor; /* Weakest single-token peak log-prob floor for this head */
} xz_wake_head_desc_t;

/*
 * Binary layout of .xzwk v1 (all tensor sections 16-byte aligned for SIMD Flash mmap):
 *
 *   [xz_wake_model_header_t : 256 bytes]
 *   [Stem1 Conv2d (1 -> stem1_ch, 3x3, s=2x2) : weights int8, bias int32, mult int32, shift int8]
 *   [Stem2 Conv2d (stem1_ch -> stem2_ch, 3x3, s=2x2) : weights int8, bias int32, mult int32, shift
 * int8] [StemProj PW (stem2_ch*10 -> ch) : weights int8[ch][stem2_ch*10], bias int32, mult int32,
 * shift int8] For b = 0 .. num_blocks - 1: [PW1 (ch -> hidden) : weights int8[hidden][ch], bias
 * int32, mult int32, shift int8] [DW  (hidden, dw_kernel) : weights int8[hidden][dw_kernel], bias
 * int32, mult int32, shift int8] [PW2 (hidden -> ch) : weights int8[ch][hidden], bias int32, mult
 * int32, shift int8] [Residual requant params in block header arrays] [Head PW (ch -> vocab_size) :
 * weights int8[vocab_size][ch], bias int32, mult int32, shift int8]
 *
 * Symmetric INT8 Quantization (zero_point = 0 everywhere):
 *   - All feature tensors and weights are signed int8 with zero_point = 0.
 *   - ReLU6 layers clamp output to [0, 127].
 *   - Output Head produces int16 Q8 logits (1.0 == 256).
 */
typedef struct __attribute__((packed, aligned(16))) {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;

    uint16_t n_mels;     /* 40 */
    uint16_t stem1_ch;   /* e.g. 16 (S3) or 8 (C3) */
    uint16_t stem2_ch;   /* e.g. 24 (S3) or 16 (C3) */
    uint16_t ch;         /* e.g. 128 (S3) or 64 (C3), multiple of 16 */
    uint16_t hidden;     /* e.g. 160 (S3) or 96 (C3), multiple of 16 */
    uint16_t num_blocks; /* e.g. 10 (S3) or 8 (C3) */
    uint16_t dw_kernel;  /* 5 or 3 */
    uint16_t vocab_size; /* e.g. 448 (Uni448 Multi-Head) or 112 (legacy) */

    uint16_t lookahead_mask; /* Bit b = 1 => block b uses 1-frame right lookahead (40ms) */
    uint16_t frame_ms;       /* Output frame stride in ms (40) */
    uint32_t total_size;     /* Total file size in bytes */

    uint8_t dilations[XZ_WAKE_MAX_BLOCKS]; /* Per-block dilation rate */

    /* Per-block residual blend: out = (res_a * skip + res_b * branch + round) >> res_shift */
    int16_t res_a[XZ_WAKE_MAX_BLOCKS];
    int16_t res_b[XZ_WAKE_MAX_BLOCKS];

    /* Global Fbank normalization: feat = clamp(((log2_q8 - mean) * scale) >> 12, -128, 127) */
    int16_t fbank_mean_q8[XZ_WAKE_N_MELS];   /* 80 bytes */
    int16_t fbank_scale_q12[XZ_WAKE_N_MELS]; /* 80 bytes */

    uint8_t res_shift[XZ_WAKE_MAX_BLOCKS]; /* Per-block residual right shift (typically 8) */
} xz_wake_model_header_t;

/* Well-known Uni448 v2 token space constants (used for automatic v1 header head discovery) */
#define XZ_WAKE_UNI448_ZH_BLANK 0u
#define XZ_WAKE_UNI448_ZH_START 1u
#define XZ_WAKE_UNI448_ZH_END 406u
#define XZ_WAKE_UNI448_EN_START 406u
#define XZ_WAKE_UNI448_EN_END 445u
#define XZ_WAKE_UNI448_EN_BLANK 445u

#ifdef __cplusplus
}
#endif

#endif /* XZ_WAKE_FORMAT_H_ */
