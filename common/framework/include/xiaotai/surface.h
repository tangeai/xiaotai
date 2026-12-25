// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Opaque display service. Only the rendering task may call it. */
/* Zeroed CPU-side pixels, never a DMA buffer. Release once after the last
 * display/canvas reference has been dropped. NULL is safe on release. */
void *xt_surface_pixels(size_t count, size_t pixel_bytes);
void xt_surface_free(void *pixels);
/* Renderer heap. Keep distinct from pixel arrays. The resize operation
 * preserves the old allocation on failure. Zero bytes releases it. */
void *xt_ui_alloc(size_t bytes);
void *xt_ui_resize(void *block, size_t bytes);
void xt_ui_free(void *block);
int xt_surface_owner(void);
int xt_surface_open(unsigned *width, unsigned *height);
void xt_surface_close(void);
int xt_surface_present(int x, int y, int width, int height, const void *pixels);
int xt_surface_pointer(int *x, int *y, int *down, int *more);
const char *xt_surface_error(void);
uint64_t xt_surface_millis(void);

#ifdef __cplusplus
}
#endif
