// SPDX-License-Identifier: MIT
#pragma once
/* Minimal single-stream surface for the private native bridge test only. */
#include <stdint.h>

typedef enum {
    ESP_H264_ERR_OK = 0, ESP_H264_ERR_FAIL = -1, ESP_H264_ERR_ARG = -2, ESP_H264_ERR_MEM = -3,
    ESP_H264_ERR_UNSUPPORTED = -5, ESP_H264_ERR_TIMEOUT = -6, ESP_H264_ERR_OVERFLOW = -7,
} esp_h264_err_t;
enum { ESP_H264_RAW_FMT_O_UYY_E_VYY = 123 };
typedef struct {
    int pic_type;
    uint8_t gop, fps;
    struct { uint16_t width, height; } res;
    struct { uint32_t bitrate; uint8_t qp_min, qp_max; } rc;
} esp_h264_enc_cfg_hw_t;
typedef struct { uint8_t *buffer; uint32_t len; } test_buffer_t;
typedef struct { test_buffer_t raw_data; uint32_t pts; } esp_h264_enc_in_frame_t;
typedef struct { test_buffer_t raw_data; uint32_t length; } esp_h264_enc_out_frame_t;
typedef struct test_encoder *esp_h264_enc_handle_t;
typedef struct test_control { int base; } *esp_h264_enc_param_hw_handle_t;

esp_h264_err_t esp_h264_enc_hw_new(const esp_h264_enc_cfg_hw_t *, esp_h264_enc_handle_t *);
esp_h264_err_t esp_h264_enc_hw_get_param_hd(esp_h264_enc_handle_t, esp_h264_enc_param_hw_handle_t *);
esp_h264_err_t esp_h264_enc_open(esp_h264_enc_handle_t);
esp_h264_err_t esp_h264_enc_force_idr(int *);
esp_h264_err_t esp_h264_enc_process(esp_h264_enc_handle_t, esp_h264_enc_in_frame_t *, esp_h264_enc_out_frame_t *);
esp_h264_err_t esp_h264_enc_close(esp_h264_enc_handle_t);
esp_h264_err_t esp_h264_enc_del(esp_h264_enc_handle_t);
