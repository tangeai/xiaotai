// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/pcm.h"

/* Board assembly only. Bind once after creating the pair, before either open.
 * The driver stores the operations and route function, not the binding. */
typedef int (*audio_pcm_route_t)(uint32_t mode, void *channel, uint32_t rate_hz, uint32_t channels);
typedef struct {
    xiaotai_chip_query_t query;
    audio_pcm_route_t route;
} audio_pcm_binding_t;

struct xiaotai_audio_input;
xiaotai_err_t xiaotai_audio_bind_pcm(const struct xiaotai_audio_input *input, audio_pcm_binding_t binding);
