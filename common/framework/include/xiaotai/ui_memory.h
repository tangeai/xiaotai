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
#ifdef __cplusplus
}
#endif
