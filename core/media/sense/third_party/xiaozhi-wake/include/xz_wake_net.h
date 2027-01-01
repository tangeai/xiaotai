/*
 * xiaozhi-wake — Zero-Copy Symmetric INT8 Streaming Dilated TCN Engine
 * Copyright (c) 2026 Terrence (https://github.com/78/xiaozhi-wake)
 * SPDX-License-Identifier: MIT
 */

#ifndef XZ_WAKE_NET_H_
#define XZ_WAKE_NET_H_

#include <stddef.h>
#include <stdint.h>
#include "xz_wake_format.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xz_wake_net_s xz_wake_net_t;

/* Validate header and return required runtime SRAM arena bytes (16-byte aligned), or 0 if invalid.
 */
size_t xz_wake_net_arena_size(const void* model_blob, size_t blob_size);

/*
 * Initialize streaming network in a caller-provided 16-byte aligned SRAM arena (zero malloc).
 * model_blob must remain valid (e.g. Flash mmap or PSRAM buffer) for the lifetime of the network.
 */
xz_wake_net_t* xz_wake_net_init(const void* model_blob, size_t blob_size, void* arena_buf,
                                size_t arena_size);

/* Clear all streaming ring buffers and lookahead delay lines. */
void xz_wake_net_reset(xz_wake_net_t* net);

/* Get model header pointer. */
const xz_wake_model_header_t* xz_wake_net_header(const xz_wake_net_t* net);

/*
 * Run one streaming 40 ms step (consumes 4 consecutive 10 ms x 40-bin int8 FBank frames).
 * Writes vocab_size int16 Q8 logits (1.0 == 256) to out_logits_q8 (if non-NULL) and/or
 * float log_softmax probabilities to out_log_probs (if non-NULL).
 */
void xz_wake_net_step(xz_wake_net_t* net, const int8_t fbank4x40[4 * XZ_WAKE_N_MELS],
                      int16_t* out_logits_q8, float* out_log_probs);

/* Batch helper for offline evaluation / host tests: runs (num_fbank_frames / 4) steps. */
int xz_wake_net_forward_batch(const void* model_blob, size_t blob_size, const int8_t* fbank_frames,
                              int num_fbank_frames, int16_t* out_logits_q8, float* out_log_probs);

#ifdef __cplusplus
}
#endif

#endif /* XZ_WAKE_NET_H_ */
