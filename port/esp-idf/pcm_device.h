// SPDX-License-Identifier: MIT
#pragma once
#include "pcm_internal.h"
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif
#include "soc/soc_caps.h"

#if SOC_I2S_SUPPORTS_TDM && defined(PCM_CODEC_DEV)
#if defined(CONFIG_CODEC_ES7210_SUPPORT)
#define PCM_HAS_ADC 1
#endif
#if defined(CONFIG_CODEC_AW88298_SUPPORT)
#define PCM_HAS_AMP 1
#endif
#endif
int pcm_device_clock(void);
int pcm_device_stop(void);
extern const xiaotai_pcm_duplex_config_t *pcm_config;
