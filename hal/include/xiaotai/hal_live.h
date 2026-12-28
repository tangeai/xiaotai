// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] Default L5 boot provider matching xiaotai_live_providers_t.prepare.
 * Initializes board hardware capabilities once before xiaotai_framework_start(),
 * writes the board XIAOTAI_NEED_* mask into *available_needs, and fills *out
 * by value (keyed headless boards keep out->poll != NULL with present == NULL
 * and width/height/strip_rows/swap_bytes cleared to 0; boards with neither
 * display nor input clear present, poll and geometry fields to 0, with
 * declared_keys set to XIAOTAI_LIVE_KEY_CAPS_EXPLICIT for explicit keys: [] or
 * 0U for legacy zero-initialized callers). Returns XIAOTAI_ERR_INVALID_ARG on
 * NULL outputs; errors leave *available_needs and *out untouched. */
xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *available_needs,
                                       xiaotai_live_display_t *out);

/* ----------------------------- optional surface presentation at live startup
 *
 * Keep xiaotai_live_display_t, xiaotai_live_video_source_t and their zero
 * initializers unchanged. Only assemblies selecting a surface need to
 * link the calls below. Do not call them on a headless or strip-only
 * target. Use the same input poll and key mask from xiaotai_live_ui_install.
 *
 * [glue] After successful hardware prepare, on the rendering task. Open once
 * before installing the UI. OK (0) returns a value copy of the surface.
 * Pass the returned surface unchanged to the UI installer. Its optional
 * accel.fill and accel.blit use the same borrowed ctx as the surface ops.
 * A NULL operation selects software fallback for that operation. The HAL
 * owns ctx until close. Quiesce and uninstall the UI before closing.
 * NULL, absent, busy or failed devices return a negative surface status and
 * leave *out untouched. Only a successful opener closes it, on the same
 * task after quiescing the renderer (also on later startup failure). Close
 * with no ownership is a no-op. Never retain a callback beyond close.
 * On any later startup failure also quiesce the renderer, call
 * xiaotai_live_ui_surface_uninstall(), then close. No renderer callbacks,
 * including video reads, after close. */
int xiaotai_live_surface_open(xiaotai_ui_surface_t *out);
void xiaotai_live_surface_close(void);

#ifdef __cplusplus
}
#endif
