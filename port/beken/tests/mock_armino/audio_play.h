// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef struct audio_play audio_play_t;
typedef enum { AUDIO_PLAY_UNKNOWN = 0, AUDIO_PLAY_ONBOARD_SPEAKER = 1 } audio_play_type_t;
typedef enum {
    AUDIO_PLAY_PAUSE = 0,
    AUDIO_PLAY_RESUME,
    AUDIO_PLAY_MUTE,
    AUDIO_PLAY_UNMUTE,
    AUDIO_PLAY_SET_VOLUME,
} audio_play_ctl_t;
typedef struct {
    uint8_t port;
    uint8_t nChans;
    uint32_t sampRate;
    uint32_t frame_size;
    uint32_t pool_size;
} audio_play_cfg_t;

#define DEFAULT_AUDIO_PLAY_CONFIG() { .port = 0, .nChans = 1, .sampRate = 8000U, .frame_size = 320U, .pool_size = 640U }

audio_play_t *audio_play_create(audio_play_type_t type, audio_play_cfg_t *cfg);
bk_err_t audio_play_open(audio_play_t *play);
bk_err_t audio_play_close(audio_play_t *play);
bk_err_t audio_play_write_data(audio_play_t *play, char *buf, uint32_t size);
bk_err_t audio_play_control(audio_play_t *play, audio_play_ctl_t ctl);
bk_err_t audio_play_destroy(audio_play_t *play);
