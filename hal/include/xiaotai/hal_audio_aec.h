// SPDX-License-Identifier: MIT
#pragma once
/* ⑤ -> audio worker in ④b. Synchronous acoustic echo cancellation.
 * The controller opens one handle per stream before starting its worker.
 * Serialize all calls on a handle externally. No reentry or calls from
 * interrupts or callbacks. Reserve scratch space at open. Processing is
 * bounded, allocation-free and never logs or waits for downstream capacity. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_hal_audio_aec xiaotai_hal_audio_aec_t;

typedef struct {
    uint32_t rate_hz;             /* positive, shared by all channels */
    uint8_t sample_bits;          /* positive, only signed 16-bit PCM supported */
} xiaotai_hal_audio_aec_config_t;

typedef struct {
    uint32_t rate_hz;             /* requested rate, no resampling */
    size_t frame_samples;         /* 1..SIZE_MAX / sizeof(int16_t) per mono block */
    uint8_t reference_channels;   /* one speaker reference when cancelling */
    bool supports_bypass;         /* accepts NULL reference on any block */
} xiaotai_hal_audio_aec_caps_t;

/* Errors throughout: XIAOTAI_ERR_INVALID_ARG for null required pointers,
 * zero config fields, out-of-range counts or overlapping buffers.
 * NOT_SUPPORTED for an unavailable backend, unsupported rate, format or
 * bypass. INVALID_STATE before HAL init, BUSY for temporary contention,
 * NO_MEM for allocation failure, TIMEOUT for an expired device wait and
 * XIAOTAI_FAIL for device faults. */

/* [any] After HAL init. Validate the exact mode without reserving resources.
 * Success reports fixed capabilities for all opens of this configuration. */
xiaotai_err_t xiaotai_hal_audio_aec_query(const xiaotai_hal_audio_aec_config_t *config,
                                         xiaotai_hal_audio_aec_caps_t *caps);

/* [engine] Validate as for query, copy config and start with empty filter
 * history. Failure leaves *out NULL and no caller resources to release. */
xiaotai_err_t xiaotai_hal_audio_aec_open(const xiaotai_hal_audio_aec_config_t *config,
                                        xiaotai_hal_audio_aec_t **out);

/* [engine, rt] One mono microphone block and its time-aligned mono reference.
 * sample_count must equal the queried frame_samples, otherwise INVALID_ARG.
 * Each non-NULL buffer spans sample_count contiguous int16_t samples. All
 * ranges must be pairwise disjoint, including the two inputs. No in-place
 * operation. The caller owns the buffers and no pointer survives the call.
 * A NULL ref_pcm with supports_bypass copies mic_pcm bit for bit to clean_pcm
 * without advancing filter history. Otherwise NULL ref_pcm is NOT_SUPPORTED.
 * Argument and unsupported-mode errors leave output and history unchanged.
 * Only success delivers a complete block. Discard output on any failure. */
xiaotai_err_t xiaotai_hal_audio_aec_process(xiaotai_hal_audio_aec_t *aec, const int16_t *mic_pcm,
                                           const int16_t *ref_pcm, int16_t *clean_pcm, size_t sample_count);

/* [engine] Stop admitting blocks, drain in-flight calls and join the worker
 * before close. NULL is a successful no-op. Otherwise consume the live
 * handle and release all resources even on device failure. Open a fresh
 * handle for a new session to isolate filter history. */
xiaotai_err_t xiaotai_hal_audio_aec_close(xiaotai_hal_audio_aec_t *aec);

#ifdef __cplusplus
}
#endif
