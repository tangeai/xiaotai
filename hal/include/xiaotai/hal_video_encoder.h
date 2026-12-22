// SPDX-License-Identifier: MIT
#pragma once
/* ⑤ -> camera worker in ④b. Synchronous, one complete picture per call.
 * The controller opens before starting the worker and closes after joining
 * it. One worker serializes encode/release per handle. No reentry or calls
 * from interrupts or callbacks. Capture and delivery callbacks must never
 * block, lock, allocate or log. Reserve buffers at open, keep the frame path
 * allocation-free and bounded, and never wait for downstream capacity. */
#include "xiaotai/hal.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_hal_video_encoder xiaotai_hal_video_encoder_t;

typedef struct {
    uint32_t input_formats;       /* mask of raw XIAOTAI_CAMERA_* formats */
    uint16_t max_width, max_height; /* visible pixels */
    uint8_t max_fps;              /* 0 if unknown */
} xiaotai_hal_video_encoder_caps_t;

#define XIAOTAI_HAL_VIDEO_QP_MAX 51U
#define XIAOTAI_HAL_VIDEO_QUALITY_MAX 100U

typedef struct {
    xiaotai_codec_t codec;        /* XIAOTAI_CODEC_H264 or XIAOTAI_CODEC_JPEG */
    xiaotai_camera_mode_t input;  /* visible size, one raw format, nominal fps */
    uint16_t rows;                /* actual rows including padding, >= input.height */
    bool full_range;              /* from XIAOTAI_CAMERA_FULL_RANGE for YUV */
    /* H.264: positive fps and bitrate, key interval 1..255 frames,
     * min_qp <= max_qp <= XIAOTAI_HAL_VIDEO_QP_MAX. Zero these fields for
     * JPEG, where input.fps may also be zero (unpaced). */
    uint32_t bitrate_bps;
    uint8_t key_interval;
    uint8_t min_qp, max_qp;
    uint8_t quality;              /* JPEG 1..100, H.264 0 */
    size_t output_capacity;       /* packet bytes to reserve, 0 selects backend default */
} xiaotai_hal_video_encoder_config_t;

typedef struct {
    const uint8_t *data;          /* read-only until release, size > 0 bytes */
    size_t size;
    uint32_t timestamp_ms;        /* captured_us / 1000 modulo 2^32, using
                                   * monotonic time at encode if capture time is absent */
    uint32_t encode_us;           /* elapsed time, 0 if unavailable */
    bool key;
    bool sps, pps, idr;           /* NAL presence in this packet, all false for JPEG */
    void *release_ctx;            /* opaque loan token, return unchanged */
} xiaotai_hal_video_packet_t;

/* Errors throughout: XIAOTAI_ERR_INVALID_ARG for null required pointers,
 * invalid values, inconsistent fields or mismatched input; NOT_SUPPORTED
 * for an unavailable codec or unsupported mode, alignment or colour range;
 * INVALID_STATE before HAL init or on a loan protocol violation; BUSY for
 * temporary contention; NO_MEM for allocation failure; TIMEOUT for a
 * bounded device wait expiring; XIAOTAI_FAIL for device or bitstream faults. */

/* [any] After successful HAL init. Query one codec identity at a time.
 * Success reports the usable formats and upper bounds, without reserving
 * resources. Open validates the exact combination. */
xiaotai_err_t xiaotai_hal_video_encoder_query(xiaotai_codec_t codec, xiaotai_hal_video_encoder_caps_t *caps);

/* [engine] Copy config. Failure leaves *out NULL and no caller resources.
 * As in hal.h, INVALID_STATE on failed startup rollback is terminal until restart. */
xiaotai_err_t xiaotai_hal_video_encoder_open(const xiaotai_hal_video_encoder_config_t *config,
                                             xiaotai_hal_video_encoder_t **out);

/* [engine] Frame must match input size, format and rows, with enough bytes
 * for the padded image. The caller keeps the camera loan through release.
 * Success lends exactly one packet. H.264 is one Annex B access unit:
 * first success and force_key require SPS and PPS before the first IDR.
 * key iff IDR with both sets, never mix IDR and non-IDR slices. After
 * losing output the caller requests force_key until a key is delivered.
 * JPEG is one complete baseline 4:2:0 image (SOI through EOI), always key.
 * Malformed, partial or missing required key output fails. Failure creates
 * no loan and retains no input. A second encode while on loan returns BUSY
 * without changing the existing packet, even if passed the same descriptor. */
xiaotai_err_t xiaotai_hal_video_encoder_encode(xiaotai_hal_video_encoder_t *encoder,
                                               const xiaotai_camera_frame_t *frame, bool force_key,
                                               xiaotai_hal_video_packet_t *packet);

/* [engine] Return the same unchanged descriptor exactly once, even on drop
 * or sink failure. Wrong handle, copy or duplicate: INVALID_STATE, no change.
 * A valid return retires the loan and clears the packet even on device
 * failure. Only then return the input frame to its camera. */
xiaotai_err_t xiaotai_hal_video_encoder_release(xiaotai_hal_video_encoder_t *encoder,
                                                xiaotai_hal_video_packet_t *packet);

/* [engine] Fence new work, finish in-flight delivery, release every successful
 * encode and join the worker before close. An outstanding loan returns BUSY
 * immediately and leaves the handle live. Otherwise consume the live handle
 * and free all resources even on device failure. */
xiaotai_err_t xiaotai_hal_video_encoder_close(xiaotai_hal_video_encoder_t *encoder);

#ifdef __cplusplus
}
#endif
