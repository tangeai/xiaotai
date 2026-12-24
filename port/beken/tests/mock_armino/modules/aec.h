// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef struct AECContext AECContext;

uint32_t aec_size(uint32_t delay_max);
void aec_init(AECContext *aec, int16_t sample_rate);
void aec_proc(AECContext *aec, int16_t *ref, int16_t *mic, int16_t *out);
