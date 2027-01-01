/*
 * xiaozhi-wake — Unified High-Level C99 API
 *
 * Zero-shot, zero-dependency, zero-copy symmetric INT8 Multi-Head Streaming TCN
 * wake-word engine for MCUs (ESP32-S3, ESP32-C3, STM32, Zephyr) and host platforms.
 *
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#ifndef XZ_WAKE_H_
#define XZ_WAKE_H_

#include <stddef.h>
#include <stdint.h>
#include "xz_wake_decoder.h"
#include "xz_wake_fbank.h"
#include "xz_wake_format.h"
#include "xz_wake_net.h"
#include "xz_wake_vocab.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XZ_WAKE_VERSION_MAJOR 0
#define XZ_WAKE_VERSION_MINOR 2
#define XZ_WAKE_VERSION_PATCH 3

/* Unified engine configuration */
typedef struct {
    xz_wake_decoder_cfg_t decoder;
    /* 1.0s sliding PCM peak amplitude floor (0..32767).
     * Default 250 (~-42 dBFS) suppresses phantom night-silence / whisper triggers.
     * Set to 0 to disable energy gating. */
    int32_t min_pcm_peak;
} xz_wake_config_t;

/* Result returned by xz_wake_feed() when a wake word is detected (or suppressed by energy floor) */
typedef struct {
    int triggered;        /* 1 if wake word triggered, 0 otherwise */
    int suppressed_quiet; /* 1 if decoder matched but blocked by min_pcm_peak */
    int keyword_id;       /* Triggered/suppressed keyword ID, or -1 */
    const char* label;    /* Pointer to keyword label (valid until keywords cleared) */
    float score;          /* Decoder score (higher = stronger match) */
    int32_t pcm_peak;     /* Sliding 1.0s PCM peak amplitude at trigger time */
    int dur_frames;       /* Matched span duration in 40 ms frames */
    int active_nb; /* Active non-blank frames inside matched DP span across keyword head(s) */
    float worst_token_lp; /* Weakest token peak log-prob in the matched sequence */
    int steps_run;        /* Number of 40 ms network steps executed in this call */
} xz_wake_result_t;

typedef struct {
    xz_wake_net_t* net;
    xz_wake_fbank_t fbank;
    xz_wake_decoder_t decoder;

    int32_t min_pcm_peak;
    int16_t energy_ring[25];
    int energy_pos;
    int32_t cur_step_peak;

    int16_t pcm_rem[XZ_WAKE_FBANK_FRAME_SHIFT];
    int pcm_rem_len;
    int8_t fbank4[4 * XZ_WAKE_N_MELS] __attribute__((aligned(16)));
    int fbank_idx;
    float log_probs[XZ_WAKE_MAX_VOCAB_SIZE];
} xz_wake_t;

/* Initialize configuration with G1-calibrated Multi-Head defaults. */
void xz_wake_default_config(xz_wake_config_t* cfg);

/* Return required 16-byte aligned network SRAM arena bytes for model_blob, or 0 if invalid. */
size_t xz_wake_net_required_arena(const void* model_blob, size_t blob_size);

/*
 * Initialize an xz_wake_t instance using caller-supplied network arena.
 * model_blob must stay valid for the lifetime of wake.
 * Call xz_wake_deinit() when finished to release any managed keyword allocations.
 * Returns 0 on success, negative error code on failure.
 */
int xz_wake_init(xz_wake_t* wake, const void* model_blob, size_t blob_size, void* net_arena,
                 size_t net_arena_size, const xz_wake_config_t* cfg);

/* Release any decoder-owned keyword allocations (does not free net_arena or model_blob). */
void xz_wake_deinit(xz_wake_t* wake);

/* Reset all streaming FBank, TCN, decoder, and PCM energy buffers. */
void xz_wake_reset(xz_wake_t* wake);

/* Model header access */
const xz_wake_model_header_t* xz_wake_model_header(const xz_wake_t* wake);

/* Multi-Head descriptor configuration */
int xz_wake_set_heads(xz_wake_t* wake, const xz_wake_head_desc_t* heads, int num_heads);

/* Custom allocator or zero-malloc external keyword array binding */
void xz_wake_set_allocator(xz_wake_t* wake, xz_wake_alloc_fn alloc_fn, xz_wake_free_fn free_fn,
                           void* ctx);
int xz_wake_set_keywords(xz_wake_t* wake, xz_wake_keyword_t** keywords, int num_keywords);

/* Managed dynamic keyword management (zero-shot, unlimited count, instant hot-swap!) */
void xz_wake_clear_keywords(xz_wake_t* wake);
int xz_wake_add_keyword_u16(xz_wake_t* wake, int id, const char* label, const uint16_t* tokens,
                            int n_tokens, const uint16_t* alt_toks, const uint8_t* alt_cnts,
                            int max_alts, float custom_threshold);
int xz_wake_add_keyword(xz_wake_t* wake, int id, const char* label, const uint8_t* tokens,
                        int n_tokens, float custom_threshold);
int xz_wake_remove_keyword(xz_wake_t* wake, int id);

/* Runtime tuning setters */
void xz_wake_set_sensitivity_offset(xz_wake_t* wake, float offset);
void xz_wake_set_cross_head_alpha(xz_wake_t* wake, float alpha);
void xz_wake_set_prefix_defer_frames(xz_wake_t* wake, int frames);
void xz_wake_set_min_pcm_peak(xz_wake_t* wake, int32_t min_pcm_peak);
void xz_wake_set_active_head_mask(xz_wake_t* wake, uint8_t head_mask);
void xz_wake_set_language_mode(xz_wake_t* wake, int language_mode);
int xz_wake_set_keyword_threshold(xz_wake_t* wake, int id, float custom_threshold);
int xz_wake_set_keyword_sensitivity(xz_wake_t* wake, int id, float offset);
int xz_wake_set_keyword_enabled(xz_wake_t* wake, int id, int enabled);

/*
 * Feed an arbitrary chunk of 16 kHz mono int16 PCM samples.
 * Returns:
 *   1  if a wake word triggered (details in *out_result if non-NULL),
 *   0  if no wake word triggered (check out_result->suppressed_quiet for quiet-floor suppression),
 *  -1  on invalid arguments.
 */
int xz_wake_feed(xz_wake_t* wake, const int16_t* pcm, size_t num_samples,
                 xz_wake_result_t* out_result);

/*
 * Feed interleaved multi-channel 16 kHz int16 PCM (extracting channel `ch_index` of `channels`).
 */
int xz_wake_feed_interleaved(xz_wake_t* wake, const int16_t* pcm, size_t total_samples,
                             int channels, int ch_index, xz_wake_result_t* out_result);

#ifdef __cplusplus
}
#endif

#endif /* XZ_WAKE_H_ */
