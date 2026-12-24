// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque display service. Only the rendering task may call it. */
int xt_surface_owner(void);
int xt_surface_open(unsigned *width, unsigned *height);
void xt_surface_close(void);
int xt_surface_present(int x, int y, int width, int height, const void *pixels);
int xt_surface_pointer(int *x, int *y, int *down, int *more);
int xt_surface_brightness(int percent);
const char *xt_surface_error(void);
uint64_t xt_surface_millis(void);

#ifdef __cplusplus
}
#endif
