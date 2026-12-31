// SPDX-License-Identifier: MIT
#pragma once
#include "chip_linux.h"
#include "xiaotai/port/pcm.h"
#include "xiaotai/port/camera.h"
#include <stddef.h>
#include <stdint.h>

/* Driver block, valid until the next read. */
typedef struct {
    uint64_t pts_us;
    size_t samples;
    int event, loud, event_error;
    float db;
} xt_audio_meta_t;

/* The selected ISP profile produces one tightly packed VGA preview. */
#define XT_NV12_WIDTH 640u
#define XT_NV12_HEIGHT 480u
#define XT_NV12_BYTES (XT_NV12_WIDTH * XT_NV12_HEIGHT * 3u / 2u)

/* Private ABI of the optional Linux peripheral object and its test doubles. */
typedef struct {
    size_t size;
    uint64_t pts_us;
    int key;
} xt_video_meta_t;

typedef struct {
    int (*recover)(void);
    int (*open)(void);
    /* Exclusive input, no duplex voice processing. Reopen before playback. */
    int (*open_unprocessed)(void);
    /* Detaches both PCM directions. Failure reports OEM restore, not a live handle. */
    int (*close)(void);
    int (*volume)(int percent);
    int (*get_volume)(void);
    int (*read)(int16_t *pcm, size_t capacity, xt_audio_meta_t *info, int detect, int timeout_ms);
    /* -EAGAIN guarantees zero samples accepted. A timeout may have written
     * samples and must not be retried. A zero budget performs one poll. */
    int (*write)(const int16_t *pcm, unsigned count, int boost, int timeout_ms);
    int (*flush)(void);
    /* Whether the optional 4:3 mode produces 3:4 encoded frames. */
    int (*video_portrait)(void);
    int (*video_open)(int four_three);
    int (*video)(uint8_t *dst, size_t cap, xt_video_meta_t *out, int request_key, int timeout_ms);
    void (*video_close)(void);
    int (*nv12)(uint8_t buffer[XT_NV12_BYTES]);
    void (*nv12_close)(void);
} xt_av_ops_t;

const xt_av_ops_t *xt_port_av(void);
