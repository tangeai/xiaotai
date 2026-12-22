// SPDX-License-Identifier: MIT
#pragma once
/* Private entry points for the HAL's preallocated sessions and checked teardown. */
#include "xiaotai/drivers/h264_encoder.h"
#include "xiaotai/drivers/jpeg_encoder.h"

xiaotai_err_t xiaotai_jpeg_open_reserved(const xiaotai_jpeg_config_t *config, size_t capacity,
                                         xiaotai_jpeg_encoder_t **out);
xiaotai_err_t xiaotai_jpeg_finish(xiaotai_jpeg_encoder_t *encoder);
xiaotai_err_t xiaotai_h264_finish(xiaotai_h264_encoder_t *encoder);
