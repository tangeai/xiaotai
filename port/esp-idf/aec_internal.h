// SPDX-License-Identifier: MIT
#pragma once
/* Private to the optional AEC implementation and its host test double. */
#include <stdint.h>
#include "xiaotai/port/err.h"

typedef struct xt_aec_device xt_aec_device_t;
/* ESP-SR 2.6.1 full duplex uses 32 ms. Verify against the SDK at open. */
enum { XT_AEC_RATE = 16000, XT_AEC_SAMPLES = XT_AEC_RATE * 32 / 1000 };

xiaotai_err_t xt_aec_create(xt_aec_device_t **out);
xiaotai_err_t xt_aec_run(xt_aec_device_t *device, const int16_t *mic, const int16_t *ref, int16_t *clean);
xiaotai_err_t xt_aec_destroy(xt_aec_device_t *device);
