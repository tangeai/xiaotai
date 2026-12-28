// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Foreground loop on the installing task. */
xiaotai_err_t xt_live_ui_begin(void);
unsigned xt_live_present(void);
bool xt_live_ui_exit_requested(void);

/* One serialized renderer. Borrow the caller identity for a view lifetime.
 * No task token or display handle is passed to a widget. */
bool xt_render_bind(void);
bool xt_render_is_current(void);
uint64_t ui_platform_millis(void);
/* For local event dispatch and short admission retries outside the owner.
 * Reject excessive sleeps by bounding each polling interval. */
void ui_platform_pause(unsigned millis);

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
