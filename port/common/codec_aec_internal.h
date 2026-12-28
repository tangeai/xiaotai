// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/codec.h"

#define CODEC_LIMIT (2U * 1024U * 1024U)
#define AEC_ALIGNMENT 16U
typedef struct aec_backend aec_backend_t;
xiaotai_err_t codec_aec_create(const xiaotai_codec_aec_config_t *, aec_backend_t **, uint32_t *samples);
void codec_aec_process(aec_backend_t *, const uint8_t *mic, const uint8_t *ref, uint8_t *out);
xiaotai_err_t codec_aec_destroy(aec_backend_t *);
const xiaotai_chip_cap_t *codec_query(void);
