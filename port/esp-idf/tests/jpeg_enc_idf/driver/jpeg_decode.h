// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"
#include "sdkconfig.h"

typedef struct jpeg_decoder_t *jpeg_decoder_handle_t;

typedef enum {
    JPEG_DECODE_OUT_FORMAT_RGB888 = 1,
    JPEG_DECODE_OUT_FORMAT_RGB565 = 2,
    JPEG_DECODE_OUT_FORMAT_GRAY = 3,
    JPEG_DECODE_OUT_FORMAT_YUV444 = 4,
    JPEG_DECODE_OUT_FORMAT_YUV422 = 5,
    JPEG_DECODE_OUT_FORMAT_YUV420 = 6,
} jpeg_dec_output_format_t;

typedef enum {
    JPEG_YUV_RGB_CONV_STD_BT601 = 0,
    JPEG_YUV_RGB_CONV_STD_BT709 = 1,
} jpeg_yuv_rgb_conv_std_t;

typedef enum {
    JPEG_DEC_RGB_ELEMENT_ORDER_BGR = 0,
    JPEG_DEC_RGB_ELEMENT_ORDER_RGB = 1,
} jpeg_dec_rgb_element_order_t;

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
    JPEG_DEC_ALLOC_INPUT_BUFFER = 0,
    JPEG_DEC_ALLOC_OUTPUT_BUFFER = 1,
} jpeg_dec_buffer_alloc_direction_t;

typedef struct {
    jpeg_dec_output_format_t output_format;
    jpeg_dec_rgb_element_order_t rgb_order;
    jpeg_yuv_rgb_conv_std_t conv_std;
} jpeg_decode_cfg_t;

typedef struct {
    int intr_priority;
    int timeout_ms;
    struct {
        uint32_t allow_pd : 1;
    } flags;
} jpeg_decode_engine_cfg_t;

typedef struct {
    uint32_t width;
    uint32_t height;
    jpeg_down_sampling_type_t sample_method;
} jpeg_decode_picture_info_t;

typedef struct {
    jpeg_dec_buffer_alloc_direction_t buffer_direction;
} jpeg_decode_memory_alloc_cfg_t;

esp_err_t jpeg_new_decoder_engine(const jpeg_decode_engine_cfg_t *dec_eng_cfg,
                                  jpeg_decoder_handle_t *ret_decoder);
esp_err_t jpeg_decoder_get_info(const uint8_t *bit_stream, uint32_t stream_size,
                                jpeg_decode_picture_info_t *picture_info);
esp_err_t jpeg_decoder_process(jpeg_decoder_handle_t decoder_engine,
                               const jpeg_decode_cfg_t *decode_cfg,
                               const uint8_t *bit_stream, uint32_t stream_size,
                               uint8_t *decode_outbuf, uint32_t outbuf_size,
                               uint32_t *out_size);
esp_err_t jpeg_del_decoder_engine(jpeg_decoder_handle_t decoder_engine);
void *jpeg_alloc_decoder_mem(size_t size, const jpeg_decode_memory_alloc_cfg_t *mem_cfg,
                             size_t *allocated_size);
