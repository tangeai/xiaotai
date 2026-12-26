// SPDX-License-Identifier: MIT
#pragma once
/* Private backend contract between hal/src/video_encoder.c (L5) and
 * port/esp-idf/video_encoder_jpeg.c (L7) or host test doubles.
 * Uses only port/include/ types so L7 never depends on L5 hal/include/. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

typedef struct xt_video_encoder_jpeg xt_video_encoder_jpeg_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    uint8_t quality;        /* 1..100 */
    size_t output_capacity; /* requested output capacity in bytes (0 = backend default) */
    uint32_t timeout_ms;    /* 0 = backend default */
} xt_video_encoder_jpeg_config_t;

typedef struct {
    const uint8_t *data;
    size_t size;
    uint32_t encode_us;
} xt_video_encoder_jpeg_packet_t;

bool xt_video_encoder_jpeg_available(void);
xiaotai_err_t xt_video_encoder_jpeg_open(const xt_video_encoder_jpeg_config_t *config,
                                         xt_video_encoder_jpeg_t **out);
xiaotai_err_t xt_video_encoder_jpeg_encode(xt_video_encoder_jpeg_t *encoder,
                                           const uint8_t *yuv420_paired, size_t in_size,
                                           xt_video_encoder_jpeg_packet_t *packet);
xiaotai_err_t xt_video_encoder_jpeg_close(xt_video_encoder_jpeg_t *encoder);
