// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"

typedef struct jpeg_encoder_t *jpeg_encoder_handle_t;

#ifndef XIAOTAI_TEST_JPEG_DOWN_SAMPLING_DEFINED
#define XIAOTAI_TEST_JPEG_DOWN_SAMPLING_DEFINED 1
typedef enum {
    JPEG_DOWN_SAMPLING_YUV444 = 0,
    JPEG_DOWN_SAMPLING_YUV422 = 1,
    JPEG_DOWN_SAMPLING_YUV420 = 2,
    JPEG_DOWN_SAMPLING_GRAY = 3,
} jpeg_down_sampling_type_t;
#endif

typedef enum {
    JPEG_ENCODE_IN_FORMAT_RGB888 = 1,
    JPEG_ENCODE_IN_FORMAT_RGB565 = 2,
    JPEG_ENCODE_IN_FORMAT_GRAY = 3,
    JPEG_ENCODE_IN_FORMAT_YUV422 = 4,
#if !(CONFIG_ESP_REV_MIN_FULL < 300)
    JPEG_ENCODE_IN_FORMAT_YUV444 = 5,
    JPEG_ENCODE_IN_FORMAT_YUV420 = 6,
#endif
} jpeg_enc_input_format_t;

typedef enum {
    JPEG_ENC_ALLOC_INPUT_BUFFER = 0,
    JPEG_ENC_ALLOC_OUTPUT_BUFFER = 1,
} jpeg_enc_buffer_alloc_direction_t;

typedef struct {
    uint32_t height;
    uint32_t width;
    jpeg_enc_input_format_t src_type;
    jpeg_down_sampling_type_t sub_sample;
    uint32_t image_quality;
    bool pixel_reverse;
} jpeg_encode_cfg_t;

typedef struct {
    int intr_priority;
    int timeout_ms;
    struct {
        uint32_t allow_pd : 1;
    } flags;
} jpeg_encode_engine_cfg_t;

typedef struct {
    jpeg_enc_buffer_alloc_direction_t buffer_direction;
} jpeg_encode_memory_alloc_cfg_t;

esp_err_t jpeg_new_encoder_engine(const jpeg_encode_engine_cfg_t *enc_eng_cfg,
                                  jpeg_encoder_handle_t *ret_encoder);
esp_err_t jpeg_encoder_process(jpeg_encoder_handle_t encoder_engine,
                               const jpeg_encode_cfg_t *encode_cfg,
                               const uint8_t *encode_inbuf, uint32_t inbuf_size,
                               uint8_t *encode_outbuf, uint32_t outbuf_size,
                               uint32_t *out_size);
esp_err_t jpeg_del_encoder_engine(jpeg_encoder_handle_t encoder_engine);
void *jpeg_alloc_encoder_mem(size_t size, const jpeg_encode_memory_alloc_cfg_t *mem_cfg,
                             size_t *allocated_size);
