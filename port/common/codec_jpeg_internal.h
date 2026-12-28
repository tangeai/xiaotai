// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/codec.h"

/* One synchronous encoder per stream. Only the backend knows its native state. */
typedef struct jpeg_backend jpeg_backend_t;
xiaotai_err_t codec_jpeg_create(uint32_t width, uint32_t height, uint32_t quality, jpeg_backend_t **out);
xiaotai_err_t codec_jpeg_process(jpeg_backend_t *, const uint8_t *input, uint32_t stride,
                                 uint8_t *output, uint32_t capacity, uint32_t *produced);
xiaotai_err_t codec_jpeg_destroy(jpeg_backend_t *);
const xiaotai_chip_cap_t *codec_jpeg_query(void);
