// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_PCM_API_VERSION_MAJOR 1U
#define XIAOTAI_PCM_API_VERSION_MINOR 1U
#define XIAOTAI_PCM_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. */
#define XIAOTAI_PCM_CAPTURE 1U
#define XIAOTAI_PCM_PLAYBACK 2U
#define XIAOTAI_PCM_REFERENCE 4U

typedef xiaotai_stream_ops_t xiaotai_pcm_ops_t;

/* Optional 1.1 control bits, never stream modes. Check the bit, minor,
 * full ops_size and callback before using the extension. Playback controls
 * take an open playback stream. Discard drops queued samples, not jobs.
 * Observe copies hardware measurements for a live capture loan only.
 * On failure output is unchanged. A missing measurement is NOT_SUPPORTED. */
#define XIAOTAI_PCM_VOLUME 8U
#define XIAOTAI_PCM_DISCARD 16U
#define XIAOTAI_PCM_OBSERVATION 32U

typedef struct {
    uint32_t struct_size;
    uint32_t event, loud; /* 0 or 1 */
    int32_t level_mdb;     /* millidecibels */
} xiaotai_pcm_observation_t;

typedef struct {
    xiaotai_pcm_ops_t stream;
    xiaotai_err_t (*set_volume)(xiaotai_stream_t *, uint32_t percent); /* 0..100 */
    xiaotai_err_t (*discard)(xiaotai_stream_t *);
    xiaotai_err_t (*observe)(xiaotai_loan_t *, xiaotai_pcm_observation_t *out);
} xiaotai_pcm_control_ops_t;

#ifdef __cplusplus
}
#endif
