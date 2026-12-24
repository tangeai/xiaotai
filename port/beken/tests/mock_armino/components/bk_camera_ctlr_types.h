// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef enum {
    IMAGE_UNKNOW = 0,
    IMAGE_MJPEG = 1,
    IMAGE_H264 = 2,
    IMAGE_YUV = 3,
} image_format_t;

typedef enum { FPS20 = 20 } sensor_fps_t;

typedef struct {
    uint8_t *frame;
    uint32_t size;
    uint32_t length;
    uint64_t timestamp;
} frame_buffer_t;

typedef struct {
    frame_buffer_t *(*malloc)(image_format_t format, uint32_t size);
    void (*complete)(image_format_t format, frame_buffer_t *frame);
} bk_dvp_callback_t;

typedef struct {
    uint16_t scl_pin;
    uint16_t sda_pin;
} bk_dvp_i2c_cfg_t;

typedef struct {
    image_format_t img_format;
    uint16_t width;
    uint16_t height;
    sensor_fps_t fps;
    uint16_t pwdn_pin;
    uint16_t reset_pin;
    bk_dvp_i2c_cfg_t i2c_config;
} bk_dvp_inner_cfg_t;

typedef struct {
    bk_dvp_inner_cfg_t config;
    const bk_dvp_callback_t *cbs;
} bk_dvp_ctlr_config_t;

#define BK_DVP_864X480_30FPS_MJPEG_CONFIG() { .img_format = IMAGE_MJPEG, .width = 864, .height = 480 }

typedef void *bk_camera_ctlr_handle_t;

typedef enum {
    DVP_IOCTL_CMD_SET_FRAME_CONFIG = 1,
    DVP_IOCTL_CMD_H264_IDR_RESET = 2,
} dvp_ioctl_cmd_t;
