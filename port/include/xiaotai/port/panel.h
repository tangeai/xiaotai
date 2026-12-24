// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Optional CPU-mapped panel. A single rendering task owns all calls. Coordinates
 * are native pixels. Buffers are tightly packed and borrowed only for present. */
int xt_panel_open(unsigned width, unsigned height);
void xt_panel_close(void);
int xt_panel_brightness(int percent);
int xt_panel_present(unsigned x, unsigned y, unsigned width, unsigned height,
                     const void *xrgb);
int xt_panel_touch(int *x, int *y, int *pressed, int *more);
const char *xt_panel_error(void);

#ifdef __cplusplus
}
#endif
