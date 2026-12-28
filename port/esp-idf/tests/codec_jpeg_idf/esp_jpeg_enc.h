// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_jpeg_common.h"
typedef void *jpeg_enc_handle_t;
typedef struct {
    int width, height, src_type, subsampling, rotate;
    uint8_t quality;
    bool task_enable;
} jpeg_enc_config_t;
#define DEFAULT_JPEG_ENC_CONFIG() {.task_enable = true}
jpeg_error_t jpeg_enc_open(jpeg_enc_config_t *, jpeg_enc_handle_t *);
jpeg_error_t jpeg_enc_process(jpeg_enc_handle_t, const uint8_t *, int, uint8_t *, int, int *);
jpeg_error_t jpeg_enc_close(jpeg_enc_handle_t);
