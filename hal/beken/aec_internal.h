// SPDX-License-Identifier: MIT
#pragma once
/* Private to the optional Beken AEC implementation over XIAOTAI_CHIP_CODEC. */
#include <stdint.h>
#include "xiaotai/port/err.h"

typedef struct xt_aec_device xt_aec_device_t;
/* Armino BK7258 AEC processes 20 ms frames (320 samples @ 16 kHz). */
enum { XT_AEC_RATE = 16000, XT_AEC_SAMPLES = XT_AEC_RATE * 20 / 1000 };

xiaotai_err_t xt_aec_create(xt_aec_device_t **out);
xiaotai_err_t xt_aec_run(xt_aec_device_t *device, const int16_t *mic, const int16_t *ref, int16_t *clean);
xiaotai_err_t xt_aec_destroy(xt_aec_device_t *device);
