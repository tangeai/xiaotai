// SPDX-License-Identifier: MIT
#pragma once
#include "codec_h264_internal.h"

/* Private device boundary. Only the native translation unit sees SDK types. */
typedef struct {
    void *encoder, *control;
} h264_device_t;

typedef struct {
    xiaotai_err_t (*prepare)(h264_device_t *, const xiaotai_stream_config_t *, const xiaotai_codec_h264_config_t *);
    xiaotai_err_t (*encode)(h264_device_t *, const uint8_t *, const xiaotai_buffer_t *, bool,
                            uint8_t *, uint32_t, uint32_t *);
    xiaotai_err_t (*stop)(h264_device_t *);
    xiaotai_err_t (*release)(h264_device_t *);
} h264_device_ops_t;

extern const h264_device_ops_t idf_h264_device;
