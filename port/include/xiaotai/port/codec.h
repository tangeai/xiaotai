// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CODEC_API_VERSION_MAJOR 1U
#define XIAOTAI_CODEC_API_VERSION_MINOR 0U
#define XIAOTAI_CODEC_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. */
#define XIAOTAI_CODEC_JPEG_ENCODE 1U
#define XIAOTAI_CODEC_JPEG_DECODE 2U
#define XIAOTAI_CODEC_H264_ENCODE 4U
#define XIAOTAI_CODEC_H264_DECODE 8U
#define XIAOTAI_CODEC_AEC 16U
#define XIAOTAI_CODEC_DENOISE 32U

typedef xiaotai_stream_ops_t xiaotai_codec_ops_t;

#ifdef __cplusplus
}
#endif
