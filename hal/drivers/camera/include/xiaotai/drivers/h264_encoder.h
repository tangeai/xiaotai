// SPDX-License-Identifier: MIT
#pragma once
/* The chip's hardware H.264 encoder (ESP32-P4) as an L4 part: camera frames in
 * (xiaotai_camera_frame_t, XIAOTAI_CAMERA_YUV420_PAIRED: the layout the camera
 * part delivers and the encoder reads), one Annex-B access unit out per frame.
 * Key frames carry SPS, PPS and an IDR slice. One task owns an encoder from
 * open() to close(); the packet points into the encoder's own output buffer
 * and is valid until the next encode() or close(). close() returns every byte
 * open() took. On other chips xiaotai_h264_available() is false and open()
 * returns XIAOTAI_ERR_NOT_SUPPORTED. Plain C11, no platform types. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

struct xiaotai_camera_frame;

#define XIAOTAI_H264_QP_MAX 51U

typedef struct {
    /* Visible size: width a multiple of 16 in 80..1920, height even in 80..2032. */
    uint16_t width, height;
    /* Rows each frame carries: height rounded up to 16 (the camera's row_align). */
    uint16_t rows;
    uint8_t fps;                 /* 1..255 */
    uint8_t key_interval;        /* frames from one key frame to the next, 1..255 */
    uint32_t bitrate_bps;        /* > 0 */
    uint8_t min_qp, max_qp;      /* min_qp <= max_qp <= XIAOTAI_H264_QP_MAX */
    /* The frames use 0..255 (BT.601 full range). The ESP32-P4 library writes no
     * colour description into the stream, so open() refuses it there. */
    bool full_range;
    /* Bytes for one encoded frame, a multiple of 128; 0: width * rows / 4. */
    size_t output_capacity;
} xiaotai_h264_config_t;

/* NAL units of an Annex-B byte stream, by start code. */
typedef struct {
    uint32_t start_codes;        /* 3- and 4-byte start codes */
    uint32_t long_start_codes;   /* 00 00 00 01 */
    uint32_t sps, pps, idr;      /* NAL types 7, 8, 5 */
    uint32_t slices;             /* NAL type 1 (non-IDR slice) */
    uint32_t other;
    bool valid;                  /* starts with a start code, no empty or forbidden-bit unit */
} xiaotai_h264_nals_t;

typedef struct {
    const uint8_t *data;         /* Annex-B, in the encoder's buffer */
    size_t size;
    bool key;                    /* SPS + PPS + IDR */
    uint32_t encode_us;
    xiaotai_h264_nals_t nals;
} xiaotai_h264_packet_t;

typedef struct {
    uint32_t frames, keys, errors;
    uint64_t raw_bytes, coded_bytes, encode_us;
} xiaotai_h264_stats_t;

typedef struct xiaotai_h264_encoder xiaotai_h264_encoder_t;

/* True when this chip has the hardware encoder and the board external RAM. */
bool xiaotai_h264_available(void);

/* XIAOTAI_ERR_NOT_SUPPORTED: no encoder here, a size it cannot do, or full range.
 * XIAOTAI_ERR_INVALID_ARG: rates or QP out of range. XIAOTAI_ERR_NO_MEM. */
xiaotai_err_t xiaotai_h264_open(const xiaotai_h264_config_t *config, xiaotai_h264_encoder_t **encoder);

/* Encodes one frame of the configured size and format; force_key makes it a
 * key frame. The packet is cleared first and filled only on success.
 * XIAOTAI_ERR_INVALID_SIZE: the frame does not match the configuration or the
 * output did not fit. XIAOTAI_FAIL: the output is not a well-formed access
 * unit. Every failure counts in stats.errors. */
xiaotai_err_t xiaotai_h264_encode(xiaotai_h264_encoder_t *encoder, const struct xiaotai_camera_frame *frame,
                                  bool force_key, xiaotai_h264_packet_t *packet);

void xiaotai_h264_stats(const xiaotai_h264_encoder_t *encoder, xiaotai_h264_stats_t *stats);

/* NULL is ignored. */
void xiaotai_h264_close(xiaotai_h264_encoder_t *encoder);

/* Counts the NAL units of an Annex-B byte stream (no allocation). */
void xiaotai_h264_scan(const uint8_t *data, size_t size, xiaotai_h264_nals_t *nals);

#ifdef __cplusplus
}
#endif
