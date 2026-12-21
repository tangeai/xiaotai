// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_PCM_API_VERSION_MAJOR 1U
#define XIAOTAI_PCM_API_VERSION_MINOR 0U
#define XIAOTAI_PCM_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. */
#define XIAOTAI_PCM_CAPTURE 1U
#define XIAOTAI_PCM_PLAYBACK 2U
#define XIAOTAI_PCM_REFERENCE 4U

typedef xiaotai_stream_ops_t xiaotai_pcm_ops_t;

#ifdef __cplusplus
}
#endif
