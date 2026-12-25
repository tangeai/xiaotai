// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/entry.h"
#include "xiaotai/live_assembly.h"
#include <stdint.h>

/* Private to this business assembly. All calls are on the startup task. */
bool companion_begin(void);
void companion_prepared(const char *url, uint32_t needs, const xiaotai_live_display_t *input);
int companion_start(const xiaotai_entry_options_t *options, const char *url, uint32_t needs);
bool companion_poll(uint8_t *brightness);
int companion_stop(void);
xiaotai_entry_fn xt_companion_run;
