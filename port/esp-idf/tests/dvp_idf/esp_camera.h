// SPDX-License-Identifier: MIT
#pragma once
#include "esp_err.h"
#include "../../../tests/idf_mock/esp_camera.h"

enum { GC2145_PID = 0x2145, GC0308_PID = 0x9b, FRAMESIZE_QVGA = 4, CAMERA_FB_IN_PSRAM = 7,
       CAMERA_GRAB_LATEST = 8, ESP_ERR_CAMERA_NOT_DETECTED = 0x20001,
       ESP_ERR_CAMERA_FAILED_TO_SET_FRAME_SIZE, ESP_ERR_CAMERA_FAILED_TO_SET_OUT_FORMAT,
       ESP_ERR_CAMERA_NOT_SUPPORTED };
typedef int ledc_timer_t;
typedef int ledc_channel_t;
typedef struct {
    int pin_pwdn, pin_reset, pin_xclk, xclk_freq_hz, ledc_timer, ledc_channel;
    int pin_sccb_sda, pin_sccb_scl, sccb_i2c_port;
    int pin_d0, pin_d1, pin_d2, pin_d3, pin_d4, pin_d5, pin_d6, pin_d7;
    int pin_vsync, pin_href, pin_pclk, pixel_format, frame_size, jpeg_quality;
    size_t fb_count;
    int fb_location, grab_mode;
} camera_config_t;
typedef struct sensor {
    struct { uint32_t PID; } id;
    struct { int framesize; } status;
    int xclk_freq_hz, pixformat;
    int (*get_reg)(struct sensor *, int, int);
} sensor_t;
esp_err_t esp_camera_init(const camera_config_t *);
esp_err_t esp_camera_deinit(void);
sensor_t *esp_camera_sensor_get(void);
bool esp_camera_get_psram_mode(void);
