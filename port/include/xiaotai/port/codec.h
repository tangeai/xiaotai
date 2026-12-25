// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CODEC_API_VERSION_MAJOR 1U
#define XIAOTAI_CODEC_API_VERSION_MINOR 1U
#define XIAOTAI_CODEC_API_VERSION_PATCH 0U

/* Select one advertised mode bit per stream. */
#define XIAOTAI_CODEC_JPEG_ENCODE 1U
#define XIAOTAI_CODEC_JPEG_DECODE 2U
#define XIAOTAI_CODEC_H264_ENCODE 4U
#define XIAOTAI_CODEC_H264_DECODE 8U
#define XIAOTAI_CODEC_AEC 16U
#define XIAOTAI_CODEC_DENOISE 32U

/* Optional v1.1 raw image transform. One frame per job. config.width/height
 * specify the output, info.width/height the input. Both are XRGB8888, with
 * x=y=0, no reference, a byte stride on input and tightly packed output.
 * Rotate clockwise by 90 degrees then scale a centered, aspect-preserving
 * crop to cover the output. Unsupported geometries may be declined without
 * borrowing any buffer. All v1 stream ownership rules still apply. */
#define XIAOTAI_CODEC_ROTATE90_COVER 64U

typedef xiaotai_stream_ops_t xiaotai_codec_ops_t;

#ifdef __cplusplus
}
#endif
