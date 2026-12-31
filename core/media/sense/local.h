// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/media_control.h"

/* Only the pipeline control owner calls these internal hooks. Prepare on
 * successful media prepare, start before admitting PCM, close after fencing
 * the producer. A timed-out observer remains quarantined until reaped. */
void xt_local_prepare(uint64_t generation, const xiaotai_media_config_t *config);
bool xt_local_enabled(uint64_t generation);
bool xt_local_scoring(uint64_t generation);
void xt_local_start(void);
xiaotai_media_status_t xt_sense_stop(uint32_t wait_ms);
