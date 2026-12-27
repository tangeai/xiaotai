// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef int16_t s16;
enum { LADC_STATE_INIT = 1, LADC_STATE_OPEN, LADC_STATE_START, LADC_STATE_STOP };
enum { AUDIO_ADC_MIC_CH = 1, MIC_PWR_ON = 2, MIC_PWR_OFF = 3, AUDIO_WAY_TYPE_DAC = 1,
       AUDIO_WAY_ERR_ALREADY_OPEN = -100, SNDCTL_IOCTL_POWER_ON = 7 };
struct audio_adc_hdl { uint8_t state; };
struct adc_mic_ch { uint16_t sample_rate; };
struct audio_adc_output_hdl {
    void *priv;
    void (*handler)(void *, s16 *, int);
};
void audio_mic_pwr_ctl(uint8_t state);
int audio_adc_mic_open(struct adc_mic_ch *, int, struct audio_adc_hdl *);
int audio_adc_mic_set_sample_rate(struct adc_mic_ch *, int);
int audio_adc_mic_set_gain(struct adc_mic_ch *, int);
int audio_adc_mic_set_buffs(struct adc_mic_ch *, s16 *, uint16_t, uint8_t);
int audio_adc_mic_start(struct adc_mic_ch *);
int audio_adc_mic_close(struct adc_mic_ch *);
void audio_adc_add_output_handler(struct audio_adc_hdl *, struct audio_adc_output_hdl *);
void audio_adc_del_output_handler(struct audio_adc_hdl *, struct audio_adc_output_hdl *);
int audio_way_open(uint32_t);
int audio_way_set_channel_num(uint32_t, uint8_t);
int audio_way_set_sample_rate(uint32_t, uint32_t);
int audio_way_get_sample_rate(uint32_t);
int audio_way_ioctrl(uint32_t, uint32_t, void *);
int audio_way_start(uint32_t);
int audio_way_output_write(s16 *, int);
int audio_way_close(uint32_t);
