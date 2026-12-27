// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Use the integrated framebuffer on the display task only. */
int openkit_mono_open(void);
bool openkit_mono_ready(void);
void openkit_mono_clear(void);
void openkit_mono_point(uint32_t x, uint32_t y);
void openkit_mono_present(void);
