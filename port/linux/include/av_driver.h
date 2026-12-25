// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/av.h"

/* Private ABI of the optional Linux peripheral object and its test doubles. */
typedef struct {
    size_t size;
    uint64_t pts_us;
    int key;
} xt_video_meta_t;

typedef struct {
    int (*recover)(void);
    int (*open)(void);
    /* Detaches both PCM directions. Failure reports OEM restore, not a live handle. */
    int (*close)(void);
    int (*volume)(int percent);
    int (*get_volume)(void);
    int (*read)(int16_t *pcm, size_t capacity, xt_audio_meta_t *info, int detect);
    int (*write)(const int16_t *pcm, unsigned count, int boost, int timeout_ms);
    int (*flush)(void);
    /* Whether the optional 4:3 mode produces 3:4 encoded frames. */
    int (*video_portrait)(void);
    int (*video_open)(int four_three);
    int (*video)(uint8_t *dst, size_t cap, xt_video_meta_t *out, int request_key);
    void (*video_close)(void);
    int (*nv12)(uint8_t buffer[XT_NV12_BYTES]);
    void (*nv12_close)(void);
} xt_av_ops_t;

const xt_av_ops_t *xt_port_av(void);
