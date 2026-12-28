// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/pcm.h"
#include <stdbool.h>
#include <stddef.h>

/* One physical endpoint. Management is serialized by the owner. The
 * backend holds all native resources, including partially opened ones. */
#define PCM_LIMIT 4096U
#define PCM_ADC XIAOTAI_PCM_EXTERNAL_ADC
#define PCM_AMP XIAOTAI_PCM_EXTERNAL_AMP
#define PCM_MODES (XIAOTAI_PCM_CAPTURE | XIAOTAI_PCM_PLAYBACK | XIAOTAI_PCM_DUPLEX)
extern const xiaotai_pcm_duplex_ops_t pcm_duplex;
const xiaotai_chip_cap_t *pcm_query(void);
bool pcm_reserved(uint32_t mode);
int pcm_hw_basic(const xiaotai_stream_config_t *config);
int pcm_hw_validate(const xiaotai_pcm_duplex_config_t *config);
int pcm_hw_open(const xiaotai_pcm_duplex_config_t *config);
int pcm_hw_capture(bool first);
int pcm_hw_start(const xiaotai_pcm_device_t *device);
int pcm_hw_control(uint32_t role, int value);
void pcm_hw_counters(xiaotai_pcm_status_t *status);
int pcm_hw_read(void *dst, size_t size, size_t *done);
int pcm_hw_write(const void *src, size_t size, size_t *done);
int pcm_hw_close(bool rx, bool duplex, int64_t deadline_us);
/* Bound a control-bus operation by the remaining serialized close budget. */
uint32_t pcm_transfer_timeout(void);
