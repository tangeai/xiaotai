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

typedef enum {
    FPS15 = (1 << 2),
    FPS20 = (1 << 3),
} frame_fps_t;

typedef frame_fps_t sensor_fps_t;

typedef struct {
    uint16_t width;
    uint16_t height;
    frame_fps_t fps;
} bk_dvp_frame_config_t;

typedef struct frame_buffer_t {
    uint32_t flag;
    uint8_t *frame;
    uint32_t size;
    uint8_t frame_crc;
    uint32_t timestamp;
    uint16_t width;
    uint16_t height;
    uint32_t length;
    uint32_t sequence;
    uint32_t h264_type;
} frame_buffer_t;

/* Matches bk_avdk_smp 398cab28 ap/include/components/dvp_camera_types.h:137. */
typedef struct {
    frame_buffer_t *(*malloc)(image_format_t format, uint32_t size);
    void (*complete)(image_format_t format, frame_buffer_t *frame, int result);
} bk_dvp_callback_t;

typedef struct {
    uint8_t id;
    uint8_t scl_pin;
    uint8_t sda_pin;
    uint32_t baud_rate;
    uint32_t flags;
} bk_dvp_i2c_config_t;

typedef struct {
    bk_dvp_i2c_config_t i2c_config;
    uint8_t reset_pin;
    uint8_t pwdn_pin;
    uint16_t img_format;
    uint16_t width;
    uint16_t height;
    uint32_t fps;
    void *user_data;
} bk_dvp_config_t;

typedef struct {
    bk_dvp_config_t config;
    const bk_dvp_callback_t *cbs;
} bk_dvp_ctlr_config_t;

#define BK_DVP_864X480_30FPS_MJPEG_CONFIG() \
    { .i2c_config = { .id = 2, .scl_pin = 0, .sda_pin = 1, .baud_rate = 100000, .flags = 0 }, \
      .reset_pin = 0xFF, .pwdn_pin = 0xFF, .img_format = IMAGE_MJPEG, .width = 864, .height = 480, .fps = FPS20 }

typedef void *bk_camera_ctlr_handle_t;

typedef enum {
    DVP_IOCTL_CMD_H264_IDR_RESET = 0,
    DVP_IOCTL_CMD_SENSOR_WRITE_REGISTER = 1,
    DVP_IOCTL_CMD_SENSOR_READ_REGISTER = 2,
    DVP_IOCTL_CMD_SET_FRAME_CONFIG = 3,
} dvp_ioctl_cmd_t;
