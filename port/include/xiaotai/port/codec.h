// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CODEC_API_VERSION_MAJOR 1U
#define XIAOTAI_CODEC_API_VERSION_MINOR 3U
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

/* Optional v1.2 control, never a mode. Requires JPEG_ENCODE, the complete
 * extended table and open_jpeg. Base open keeps its original defaults. */
#define XIAOTAI_CODEC_JPEG_QUALITY 128U

typedef struct {
    xiaotai_codec_ops_t stream;
    /* Task only, serialized per stream. Open JPEG_ENCODE for YUYV input
     * and baseline 4:2:0 output. Fixed quality 1..100 (higher is better).
     * Reserve staging at open. Payloads still belong to the caller.
     * NULL, bad mode/geometry/quality: INVALID_ARG. Short config or frame
     * exceeding limit: INVALID_SIZE. Unsupported format/profile: NOT_SUPPORTED.
     * Failure leaves both outputs unchanged. Use stream submit/wait/cancel/
     * close unchanged, including timeout and buffer ownership rules. */
    xiaotai_err_t (*open_jpeg)(const xiaotai_stream_config_t *config, uint32_t quality,
                               xiaotai_stream_t **out, uint32_t *alignment);
} xiaotai_codec_jpeg_ops_t;

/* Optional v1.3 control, never a mode. Requires AEC, full ops_size and
 * open_aec. The v1.2 slot stays in place even without JPEG_QUALITY (NULL).
 * Base open and its defaults are unchanged. */
#define XIAOTAI_CODEC_AEC_CONFIG 256U

typedef struct {
    uint32_t struct_size;
    uint32_t filter_blocks;   /* Positive echo tail length in processing blocks. */
    uint32_t high_performance; /* 0 low cost, 1 high performance. */
    uint32_t suppression;     /* 0 normal, 1 aggressive, 2 very aggressive. */
} xiaotai_codec_aec_config_t;

typedef struct {
    xiaotai_codec_jpeg_ops_t base;
    /* Serialized task calls. Open full-duplex mono S16LE AEC. Copy both
     * configs and reserve staging before success. Return a fixed positive
     * samples_per_block and common byte alignment. Each submit borrows
     * separate mic, synchronous reference and clean output for one block
     * (2 * samples_per_block bytes each) until wait or cancel succeeds.
     * NULL or malformed: INVALID_ARG. Short inputs or oversized block:
     * INVALID_SIZE. Unsupported settings: NOT_SUPPORTED, never substituted.
     * Open failure leaves all outputs unchanged. On close failure retain
     * stream and outstanding jobs for reaping and retry base.stream.close. */
    xiaotai_err_t (*open_aec)(const xiaotai_stream_config_t *config,
                              const xiaotai_codec_aec_config_t *options,
                              xiaotai_stream_t **out, uint32_t *alignment,
                              uint32_t *samples_per_block);
} xiaotai_codec_aec_ops_t;

#ifdef __cplusplus
}
#endif
