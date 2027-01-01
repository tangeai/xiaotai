// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/pcm.h"

/* Board assembly only. Bind once after creating the pair, before either open. */
typedef struct {
    xiaotai_chip_query_t query;
} audio_pcm_binding_t;

struct xiaotai_audio_input;
xiaotai_err_t xiaotai_audio_bind_pcm(const struct xiaotai_audio_input *input, audio_pcm_binding_t binding);
