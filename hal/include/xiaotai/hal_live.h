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

/* Optional acceleration for the prepared RGB565 strip display. Independent
 * of surface_open and its ctx. The root owns one stable, initially zero
 * record through release. Only its address identifies the loan. Pass ops
 * by value and ctx unchanged to the renderer, never the release authority.
 * The provider owns ctx (NULL is valid) and keeps it and the callbacks
 * valid until release. Empty means both operations and ctx are NULL.
 * Each missing operation selects software rendering. */
typedef struct {
    xiaotai_ui_surface_accel_t ops;
    void *ctx;
} xiaotai_hal_live_accel_t;

/* [glue] Once after successful prepare and before framework start. Serialize
 * both calls on the preparing task with prepare, startup and teardown.
 * No ISR, reentry or concurrent access. Neither call invokes the renderer.
 * Check in order: NULL out -> XIAOTAI_ERR_INVALID_ARG; not ready (including
 * failed prepare or reset), active framework or outstanding loan (even for
 * the same out) -> XIAOTAI_ERR_INVALID_STATE; nonempty out -> INVALID_ARG;
 * no strip presenter, no accelerator or failed optional warmup ->
 * XIAOTAI_ERR_NOT_SUPPORTED. Only the last case selects software fallback.
 * XIAOTAI_OK writes at least one operation and starts the loan. All errors
 * preserve *out and any existing loan. Do not modify or move a live record.
 *
 * [renderer] fill/blit run synchronously, serially on one rendering task,
 * never in an ISR. Pass the borrowed ctx even when NULL. The provider
 * serializes shared hardware and retains no buffers or work after return.
 * Use XIAOTAI_UI_SURFACE_* statuses, not xiaotai_err_t. NULL required buffer,
 * pixels or rect, zero area, out-of-bounds rect or insufficient capacity ->
 * ERR_INVALID_ARG. Only RGB565, clockwise rotations 0..3, a packed dst
 * and a src stride of at least 2 * width bytes (0 means packed). A short
 * src stride -> ERR_INVALID_ARG. Unsupported format, stride or rotation
 * -> ERR_NOT_SUPPORTED.
 * Wrong ctx or unready hardware -> ERR_INVALID_STATE. Contention -> ERR_BUSY,
 * expired deadline -> ERR_TIMEOUT, other device failure -> ERR_FAIL.
 * On any failure allow software redraw of the entire destination rectangle
 * immediately. Never write outside it or modify the source. */
xiaotai_err_t xiaotai_hal_live_accel_borrow(xiaotai_hal_live_accel_t *out);

/* [glue] After framework shutdown and UI cleanup, also on startup failure
 * before framework start. All calls and frame loans must have ended. Never
 * reset/stop the provider first. Check in order:
 * - NULL loan -> XIAOTAI_ERR_INVALID_ARG.
 * - Empty record -> XIAOTAI_OK even while the framework is active.
 *   This no-op never releases another loan.
 * - Active framework, no outstanding loan or wrong record address
 *   (including a copy) -> XIAOTAI_ERR_INVALID_STATE without mutation.
 * Success on the original invalidates all copies, zeros *loan and permits
 * another borrow without closing the display. No use of old callbacks or
 * ctx after release. */
xiaotai_err_t xiaotai_hal_live_accel_release(xiaotai_hal_live_accel_t *loan);

/* Optional fused RGB565 transform and presentation for the prepared strip
 * display. Independent of the fill/blit loan. [renderer] One synchronous,
 * bounded call per frame at most, serialized with strip presentation and
 * shared hardware. Never call from an ISR or reenter the renderer.
 *
 * Read only src->pixels (width, height, stride_bytes, size and swap_bytes
 * as in xiaotai_live_video_frame_t). Ignore sequence and token. Rotate by
 * rotation_deg clockwise (0/90/180/270), then fit the whole picture inside
 * dst preserving aspect ratio, centred. Fill all remaining pixels of dst
 * with bg_rgb565 (numeric RGB565). Map logical coordinates and byte order
 * to the panel once. Never widen or write outside dst, even on failure.
 *
 * XIAOTAI_ERR_INVALID_ARG for NULL src/pixels/dst, zero dimensions, bad
 * rotation, stride < 2 * width, size < stride * height or dst outside the
 * display (check with wide arithmetic). XIAOTAI_ERR_NOT_SUPPORTED for a
 * valid but unsupported transform, layout or alignment. Both leave the
 * display untouched. XIAOTAI_ERR_INVALID_STATE if unprepared, XIAOTAI_ERR_BUSY
 * on contention, XIAOTAI_ERR_TIMEOUT on deadline, XIAOTAI_FAIL otherwise.
 * XIAOTAI_OK means every pixel of dst has been submitted synchronously.
 *
 * All returns, including BUSY and TIMEOUT, end all access to caller data.
 * For DMA that can outlive the deadline use private staging, quarantine
 * in-flight slots until completion and fence late writes against subsequent
 * presentation (#1356). The caller may immediately release src and redraw. */
typedef struct {
    xiaotai_err_t (*present_video_rect)(void *ctx, const xiaotai_live_video_frame_t *src,
                                        const xiaotai_ui_surface_rect_t *dst, uint16_t bg_rgb565);
    void *ctx;
} xiaotai_hal_live_video_presenter_t;

/* [glue] Optional query after prepare, before start. No resources acquired.
 * Unprepared, headless or unsupported returns an empty record (both NULL).
 * Pass the operation and ctx (possibly NULL) unchanged to the matching UI
 * display. Borrowed until display teardown. Drain and reset UI first. */
xiaotai_hal_live_video_presenter_t xiaotai_hal_live_video_presenter(void);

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
