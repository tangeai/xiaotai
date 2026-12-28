// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/stream.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_CODEC_API_VERSION_MAJOR 1U
#define XIAOTAI_CODEC_API_VERSION_MINOR 4U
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

/* Optional v1.4 control, never a mode. Requires H264_ENCODE, the complete
 * table and both tail entries. Preserve all v1.3 slots even when absent.
 * Use the bit position to distinguish this flag from a fixed video
 * dimension in the renderer layout check. */
#define XIAOTAI_CODEC_H264_CONFIG (1U << 9)

typedef struct {
    uint32_t struct_size;
    uint32_t rows;          /* Even, >= visible height, including bottom padding. */
    uint32_t fps;           /* Positive integer frames per second. */
    uint32_t key_interval;  /* Positive frame distance between IDRs. 1 = all IDR. */
    uint32_t bitrate_bps;   /* Positive target bits per second. */
    uint32_t min_qp, max_qp; /* Inclusive, 0 <= min_qp <= max_qp <= 51. */
    uint32_t full_range;    /* BT.601 matrix. 0 limited, 1 full (must signal full range). */
} xiaotai_codec_h264_config_t;

typedef struct {
    xiaotai_codec_aec_ops_t base;
    /* Serialized task calls only, never ISR. Copy configs and reserve staging at open.
     * YUV420_PAIRED: even visible size, stride = width / 2 * 3, bytes =
     * stride * rows. Return power-of-two alignments for input address and
     * for both output address and capacity. Failure leaves outputs unchanged.
     * Resource in use: BUSY. Reservation failed: NO_MEM. NULL or malformed:
     * INVALID_ARG. Short config or overflow: INVALID_SIZE.
     * Unsupported settings: NOT_SUPPORTED, never silently substituted. */
    xiaotai_err_t (*open_h264)(const xiaotai_stream_config_t *config,
                               const xiaotai_codec_h264_config_t *options,
                               xiaotai_stream_t **out, uint32_t *input_alignment,
                               uint32_t *output_alignment);
    /* One Annex B access unit. First frame is IDR. Every IDR carries SPS
     * and PPS before its slices in the same unit. An IDR at n starts a new
     * period: next IDR at n + key_interval unless forced or recovering.
     * force_idr = 1 forces this frame and restarts that count. Zero is
     * ordinary submit with NULL reference. After job failure or successful
     * cancellation the port must resume with an IDR. Rejected submissions
     * and wait/cancel timeouts do not advance or reset the count.
     * Misaligned input/output address: INVALID_ARG. Misaligned output
     * capacity: INVALID_SIZE. Borrow separate payloads until wait or cancel
     * succeeds. Base open stream or stopping: INVALID_STATE.
     * Queue full or close with pending jobs: BUSY.
     * On any close failure retain stream and jobs for reaping and retry. */
    xiaotai_err_t (*submit_h264)(xiaotai_stream_t *stream, const uint8_t *input,
                                 const xiaotai_buffer_t *info, uint32_t force_idr,
                                 uint8_t *output, uint32_t capacity, xiaotai_job_t **job);
} xiaotai_codec_h264_ops_t;

#ifdef __cplusplus
}
#endif
