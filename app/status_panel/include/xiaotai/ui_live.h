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

/* [glue] app/status_panel polls input and renders only the T1 monochrome
 * fallback. Colour, touch and dual-eye pages belong to app/companion_ui
 * and its themes. Fills *out by value before xiaotai_framework_start().
 * NULL out returns XIAOTAI_ERR_INVALID_ARG. Errors leave *out untouched. */
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out);

/* [glue] Before xiaotai_framework_start(), install or clear a borrowed
 * video source. Copy *source by value without retaining its address.
 * app/status_panel stores, exposes and clears shared display/input and
 * video bindings without acquiring or rendering frames. Shared app/ui_core
 * and the colour themes handle video playback.
 *
 * Optional. Passing NULL or a source with both acquire and release NULL
 * restores the default of no video source. If only one callback is set,
 * return XIAOTAI_ERR_INVALID_ARG and leave the installed source unchanged.
 * Returns XIAOTAI_ERR_INVALID_STATE while the framework is active. */
xiaotai_err_t xiaotai_live_video_ui_install(const xiaotai_live_video_source_t *source);

/* [glue/renderer] Nonblocking snapshots of the shared bindings. True for an
 * installed display/input value (even headless), or a nonempty video source,
 * respectively. On true copy the table by value if out is non-NULL. NULL
 * only tests presence. False leaves *out untouched. No callback or transfer
 * of ownership. Read only while bindings are stable, never during install,
 * replacement, clear or reset. Discard copies before such changes or before
 * provider teardown. Never use these snapshots from an ISR. */
bool xiaotai_live_ui_installed(xiaotai_live_display_t *out);
bool xiaotai_live_video_ui_installed(xiaotai_live_video_source_t *out);

/* [glue] Optional companion factory for RGB565 products only. On the
 * installing task, after ui_install and optional video_ui_install, before
 * framework start. Use the two snapshots above. Keep both bindings fixed
 * through cleanup. Serialize install, startup, cleanup and reset. No ISR,
 * callback reentry or concurrent lifecycle calls.
 *
 * Check in order (XIAOTAI_ERR_*):
 * - INVALID_ARG: NULL out or non-NULL accel_ctx without an operation.
 * - INVALID_STATE: active framework, missing display/input installation,
 *   or existing companion binding (including a repeat).
 * - NOT_SUPPORTED: no RGB565 presenter, non-primary display selection,
 *   or configuration selects the panel.
 * - INVALID_SIZE: display or video canvas size or alignment overflows capacity.
 * - At surface registration, xiaotai_ui_surface_register reports INVALID_STATE
 *   for an initialized engine before checking for a free slot (NO_MEM).
 * Only NOT_SUPPORTED, INVALID_SIZE and NO_MEM allow the root to select the
 * installed status panel. All other errors abort startup, including
 * INVALID_STATE at registration.
 * All failures unwind only this attempt, preserve *out and previous
 * bindings and retain no new callbacks. The caller still owns its loans.
 *
 * Without a video source or if canvas allocation fails, keep the base
 * companion UI without using video or acceleration. With NULL accel_ctx,
 * NULL accel or two NULL operations select software. Either operation
 * alone is valid, including with NULL ctx. Missing or failed operations
 * fall back to software for that operation without retry in this frame.
 * Only the renderer calls fill/blit, serially and synchronously, with the
 * supplied accel_ctx. Finish reading a frame before its matching release.
 *
 * XIAOTAI_OK copies the tables by value, never retaining their addresses.
 * Write valid v1 options (non-NULL ui_app, immutable modules) and a
 * non-NULL cleanup into *out. The root assumes cleanup immediately,
 * even if option validation or the later factory call fails. Keep borrowed
 * contexts and module storage valid through cleanup. Call ui_app once
 * before framework start. NULL output -> INVALID_ARG, inactive binding,
 * repeat call or active framework -> INVALID_STATE. Only OK writes the
 * application by value. Propagate its error without retry.
 *
 * [glue] After stopping ticks and the framework, invoke cleanup on the
 * installing task, also on partial startup failure. It stops and joins
 * rendering, returns outstanding frames and clears the companion canvas,
 * callbacks and contexts without releasing provider resources or changing
 * shared bindings. While active it does nothing and must be retried. Safe
 * to repeat before rebind. Discard the old cleanup before a new bind. */
xiaotai_err_t xiaotai_live_ui_companion_bind(
    const xiaotai_ui_surface_accel_t *accel, void *accel_ctx, xiaotai_live_ui_provider_t *out);

/* [renderer] At most one bounded, synchronous call per frame on a single
 * rendering task, serialized with strip presentation and shared hardware.
 * Never call from an ISR or reenter the renderer.
 *
 * Borrow the RGB565 frame read-only. Rotate clockwise by src->rotation_deg
 * (0/90/180/270), then fit the entire picture inside logical dst, centred
 * with its aspect ratio preserved. Fill the margins with the numeric RGB565
 * colour bg_rgb565. Never modify src or its pixels, or write outside dst.
 *
 * Only XIAOTAI_OK confirms synchronous submission of every pixel in dst.
 * On any error, including XIAOTAI_ERR_NOT_SUPPORTED, XIAOTAI_ERR_BUSY or
 * XIAOTAI_ERR_TIMEOUT, the caller falls back to normal LVGL drawing for
 * the same frame.
 * Every return ends all access to caller data. Allow immediate frame release
 * and redraw without late writes, even on contention or timeout. */
typedef xiaotai_err_t (*xiaotai_live_video_present_fn_t)(void *ctx, const xiaotai_live_video_frame_t *src,
                                                         const xiaotai_ui_surface_rect_t *dst, uint16_t bg_rgb565);

/* [glue] On the installing task after companion bind, before UI engine
 * initialization and framework start. No ISR, reentry or concurrent calls.
 *
 * Check in order.
 * 1. Return XIAOTAI_ERR_INVALID_ARG for NULL present_video_rect with
 *    non-NULL ctx.
 * 2. Return XIAOTAI_ERR_INVALID_STATE if the framework is active, the UI
 *    engine is initialized or the companion is unbound.
 *
 * A successful install replaces the presenter and optional ctx on the
 * bound display and returns XIAOTAI_OK. Passing (NULL, NULL) clears the
 * presenter and returns XIAOTAI_OK even if already clear. Propagate
 * registration errors. Every error leaves the previous binding unchanged.
 *
 * The UI borrows the callback and ctx until replacement, clearing or
 * companion cleanup. Drain and reset the UI before releasing provider
 * resources, including on partial startup failure. */
xiaotai_err_t xiaotai_live_ui_companion_video_presenter_install(
    xiaotai_live_video_present_fn_t present_video_rect, void *ctx);

/* [glue] On the installing task, after quiescing callers, framework shutdown
 * and any companion cleanup or surface uninstall. Also after partial startup
 * failure. Clear shared display/input and video bindings and fallback view
 * state. No provider callbacks, device close or loan release. Safe to repeat
 * before reinstall. Never race install, rendering or other teardown. */
void xiaotai_live_ui_reset(void);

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
