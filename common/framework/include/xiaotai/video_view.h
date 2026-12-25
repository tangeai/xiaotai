// SPDX-License-Identifier: MIT
#pragma once
enum { XT_VIDEO_WECHAT = 2, XT_VIDEO_CALL = 4 };
#include <stddef.h>
#include <stdint.h>

#define APP_VIDEO_WIDTH 720u
#define APP_VIDEO_HEIGHT 512u
#define APP_VIDEO_STRIDE (APP_VIDEO_WIDTH * 4u)
#define APP_VIDEO_BYTES (APP_VIDEO_STRIDE * APP_VIDEO_HEIGHT)
#define APP_VIDEO_MAX_JPEG (256u * 1024u)
#define APP_VIDEO_MAX_INPUT_SIDE 640u
#define APP_VIDEO_MAX_FPS 15u

typedef enum {
    APP_VIDEO_FIT_CONTAIN = 0,
    APP_VIDEO_FIT_COVER = 1
} AppVideoFit;

typedef struct {
    uint64_t sequence, epoch, generation;
    uint64_t received_ms, decoded_ms;
    uint32_t timestamp_ms;
    unsigned source_width, source_height; /* Original JPEG dimensions. */
    unsigned rotation_cw; /* Applied before fitting into the canvas. */
    AppVideoFit fit;
    unsigned crop_x, crop_y, crop_width, crop_height; /* Rotated source coordinates. */
    unsigned x, y, width, height; /* Aspect-preserving content in the video viewport. */
    int business, valid;
} AppVideoFrameInfo;
int app_video_copy_latest(void *bgra, size_t capacity, uint64_t after_sequence,
                          AppVideoFrameInfo *info);
