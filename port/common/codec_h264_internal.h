// SPDX-License-Identifier: MIT
#pragma once
#include "codec_internal.h"
#include <stdbool.h>

#define H264_LIMIT (1920U * 2032U / 2U * 3U)

typedef struct h264_backend h264_backend_t;
bool codec_h264_available(void);
xiaotai_err_t codec_h264_create(const xiaotai_stream_config_t *, const xiaotai_codec_h264_config_t *,
                                h264_backend_t **, uint32_t *input_alignment, uint32_t *output_alignment);
xiaotai_err_t codec_h264_process(h264_backend_t *, const uint8_t *, const xiaotai_buffer_t *, bool idr,
                                 uint8_t *, uint32_t capacity, uint32_t *produced);
xiaotai_err_t codec_h264_destroy(h264_backend_t *);
