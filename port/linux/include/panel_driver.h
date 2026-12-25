// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/panel.h"

int xt_panel_open(unsigned width, unsigned height);
void xt_panel_close(void);
int xt_panel_present(unsigned x, unsigned y, unsigned width, unsigned height,
                     const void *xrgb);
