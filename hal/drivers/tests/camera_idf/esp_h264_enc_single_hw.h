// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef enum {
    ESP_H264_ERR_OK = 0,
    ESP_H264_ERR_FAIL = -1,
    ESP_H264_ERR_ARG = -2,
    ESP_H264_ERR_MEM = -3,
    ESP_H264_ERR_UNSUPPORTED = -5,
    ESP_H264_ERR_TIMEOUT = -6,
    ESP_H264_ERR_OVERFLOW = -7,
} esp_h264_err_t;

#define ESP_H264_RAW_FMT_O_UYY_E_VYY 1

typedef struct {
    int dummy;
} esp_h264_enc_param_t;

typedef struct {
    esp_h264_enc_param_t base;
} esp_h264_enc_param_hw_t;

typedef esp_h264_enc_param_hw_t *esp_h264_enc_param_hw_handle_t;
typedef void *esp_h264_enc_handle_t;

typedef struct {
    int pic_type;
    uint8_t gop;
    uint8_t fps;
    struct {
        uint16_t width;
        uint16_t height;
    } res;
    struct {
        uint32_t bitrate;
        uint8_t qp_min;
        uint8_t qp_max;
    } rc;
} esp_h264_enc_cfg_hw_t;

typedef struct {
    struct {
        uint8_t *buffer;
        uint32_t len;
    } raw_data;
    uint32_t pts;
} esp_h264_enc_in_frame_t;

typedef struct {
    struct {
        uint8_t *buffer;
        uint32_t len;
    } raw_data;
    uint32_t length;
} esp_h264_enc_out_frame_t;

esp_h264_err_t esp_h264_enc_hw_new(const esp_h264_enc_cfg_hw_t *cfg, esp_h264_enc_handle_t *out_enc);
esp_h264_err_t esp_h264_enc_hw_get_param_hd(esp_h264_enc_handle_t enc, esp_h264_enc_param_hw_handle_t *out_param);
esp_h264_err_t esp_h264_enc_open(esp_h264_enc_handle_t enc);
esp_h264_err_t esp_h264_enc_close(esp_h264_enc_handle_t enc);
esp_h264_err_t esp_h264_enc_del(esp_h264_enc_handle_t enc);
esp_h264_err_t esp_h264_enc_force_idr(esp_h264_enc_param_t *param);
esp_h264_err_t esp_h264_enc_process(esp_h264_enc_handle_t enc, esp_h264_enc_in_frame_t *in_frame,
                                    esp_h264_enc_out_frame_t *out_frame);
