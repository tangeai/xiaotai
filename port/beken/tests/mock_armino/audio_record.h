// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>

typedef struct audio_record audio_record_t;
typedef enum { AUDIO_RECORD_UNKNOWN = 0, AUDIO_RECORD_ONBOARD_MIC = 1 } audio_record_type_t;
typedef enum {
    AUDIO_RECORD_PAUSE = 0,
    AUDIO_RECORD_RESUME,
    AUDIO_RECORD_SET_ADC_GAIN,
} audio_record_ctl_t;
typedef struct {
    uint8_t port;
    uint8_t nChans;
    uint32_t sampRate;
    uint8_t bitsPerSample;
    int adc_gain;
    uint32_t frame_size;
    uint32_t pool_size;
} audio_record_cfg_t;

#define DEFAULT_AUDIO_RECORD_CONFIG() { .port = 0, .nChans = 1, .sampRate = 8000U, .bitsPerSample = 16, .adc_gain = 0x2d, .frame_size = 320U, .pool_size = 640U }

audio_record_t *audio_record_create(audio_record_type_t type, audio_record_cfg_t *cfg);
bk_err_t audio_record_open(audio_record_t *rec);
bk_err_t audio_record_close(audio_record_t *rec);
bk_err_t audio_record_read_data(audio_record_t *rec, char *buf, uint32_t size);
bk_err_t audio_record_control(audio_record_t *rec, audio_record_ctl_t ctl);
bk_err_t audio_record_destroy(audio_record_t *rec);
