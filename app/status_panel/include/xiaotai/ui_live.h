// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* [glue] Single-shot assembly injection of L5 display/input value callbacks
 * into L1 before xiaotai_framework_start(). Copies *display by value without
 * retaining the caller pointer. Keyed headless boards (poll != NULL with
 * present == NULL and width/height/strip_rows/swap_bytes cleared to 0) and
 * boards with neither display nor input (present == NULL, poll == NULL,
 * geometry fields cleared to 0, and declared_keys equal to
 * XIAOTAI_LIVE_KEY_CAPS_EXPLICIT for explicit keys: [] or 0U for legacy
 * zero-initialized callers) are valid.
 * Returns XIAOTAI_ERR_INVALID_ARG on NULL or inconsistent geometry/callbacks,
 * XIAOTAI_ERR_INVALID_STATE on repeat install or after framework startup. */
xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display);

/* [glue] L1 app/status_panel production UI application descriptor provider.
 * Wraps live_screen binding and poll/render stepping, filling *out by value
 * before xiaotai_framework_start(). Returns XIAOTAI_ERR_INVALID_ARG on NULL
 * out; errors leave *out untouched. */
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out);

/* [glue] Install or clear the borrowed live video frame source consumed by L1
 * UI renderers (app/status_panel and app/companion_ui / app/ui_core) before
 * xiaotai_framework_start(). Copies *source by value without retaining the
 * caller pointer.
 *
 * Optional for products without live video display: when never called, L1 runs
 * with no video source. Passing NULL, or a cleared source where both acquire
 * and release are NULL, unbinds any previously installed source and restores
 * the default no-source state. Returns XIAOTAI_ERR_INVALID_ARG when only one
 * of acquire/release is non-NULL (leaving the installed source unchanged), and
 * XIAOTAI_ERR_INVALID_STATE while the framework is active. */
xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source);

/* [glue] Once after successful xiaotai_live_ui_install (input only,
 * present == NULL) and before framework start. Copy *surface and both
 * function pointers on success. The provider owns its context until close.
 * No install error changes prior bindings. No implicit video.
 *
 * NULL surface or exactly one non-NULL video callback: INVALID_ARG.
 * Require the current version (NOT_SUPPORTED) and complete descriptor
 * (INVALID_SIZE) before reading the tail. Only synchronous XRGB8888
 * PARTIAL presentation is supported. Other formats or modes, or non-NULL
 * ops.flush: NOT_SUPPORTED. Require nonzero width, height, phys_width and
 * phys_height, 1..height strip_rows, rotation <= 3, reserved == 0,
 * buffer_count == 0, non-NULL ops.present and NULL ops.acquire_buffer.
 * Malformed descriptors: INVALID_ARG.
 *
 * Missing input install, non-NULL RGB565 presenter, repeat or late surface
 * install: INVALID_STATE. Only the relative order with
 * xiaotai_live_video_ui_install is unrestricted. Whichever is second must
 * reject combining any installed surface (even without copy callbacks)
 * with a nonempty borrowed RGB565 source (INVALID_STATE). A NULL or
 * empty borrowed source never changes the installed surface. */
xiaotai_err_t xiaotai_live_ui_surface_install(
    const xiaotai_ui_surface_t *surface, xiaotai_live_video_generation_fn generation,
    xiaotai_live_video_copy_fn copy);

/* [glue] Optional L1 peer of surface_install. Call on the installing
 * task after preventing new renderer calls and joining any in progress,
 * before xiaotai_live_surface_close(). Required on shutdown and on any
 * startup failure after a successful install, including failures before
 * framework_start. Does not depend on framework activity or a module
 * shutdown callback. Invalidate the copied surface (including ops, ctx
 * and accel), generation and copy callbacks and any cached picture state.
 * Do not call the provider, close the device or change the input binding
 * or borrowed source. No-op if not installed; safe to repeat. A new
 * install still requires an inactive framework and valid input binding. */
void xiaotai_live_ui_surface_uninstall(void);

#ifdef __cplusplus
}
#endif
