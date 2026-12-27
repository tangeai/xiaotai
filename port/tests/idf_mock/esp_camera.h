// SPDX-License-Identifier: MIT
#pragma once
#include <sys/time.h>
enum { PIXFORMAT_YUV422, PIXFORMAT_JPEG };
typedef struct {
    uint8_t *buf;
    size_t len, width, height;
    int format;
    struct timeval timestamp;
} camera_fb_t;
bool esp_camera_available_frames(void);
camera_fb_t *esp_camera_fb_get(void);
void esp_camera_fb_return(camera_fb_t *fb);
