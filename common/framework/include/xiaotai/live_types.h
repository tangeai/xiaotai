// SPDX-License-Identifier: MIT
#pragma once
/* Shared live values and callback types only (ADR 0006).
 * [renderer] is the single task that renders and presents the surface. */
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/framework.h"
#include "xiaotai/ui_surface.h"
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_LIVE_ASSEMBLY_VERSION 1U
#define XIAOTAI_LIVE_SETUP_NAME_MAX 33U    /* includes NUL */
#define XIAOTAI_LIVE_SETUP_ADDRESS_MAX 48U /* includes NUL */

/* Optional startup selection, independent of xiaotai_live_providers_t.
 * [glue] Call the selected provider once after input/video binding and
 * before framework start, under the same output contract as live_ui_app.
 * Propagate errors without retrying another provider. The console stays
 * separate. No registration or a NULL ui_app selects xiaotai_live_ui_app. */
#define XIAOTAI_LIVE_OPTIONS_VERSION 1U
typedef xiaotai_err_t (*xiaotai_live_ui_app_fn)(xiaotai_application_t *out);

typedef struct xiaotai_live_options {
    uint16_t version; /* XIAOTAI_LIVE_OPTIONS_VERSION */
    uint16_t size;    /* sizeof(xiaotai_live_options_t) */
    xiaotai_live_ui_app_fn ui_app;
    /* Append in array order after the built-in modules. Framework dependency
     * ordering still applies. Each entry requires a nonempty name. The array
     * is NULL iff count is zero. */
    const xiaotai_module_t *const *modules;
    size_t module_count;
} xiaotai_live_options_t;

/* [glue] A UI provider returns this value before startup. Keep the v1
 * options layout unchanged. The selected modules and their pointer array
 * remain immutable through shutdown. After accepting the selection, the
 * root calls the optional cleanup once on the installing task after the
 * renderer has stopped, including on later startup failure. */
typedef struct {
    xiaotai_live_options_t options;
    void (*cleanup)(void);
} xiaotai_live_ui_provider_t;

/* [glue] Fetch the selection once. NULL out: INVALID_ARG. On error leave
 * the output untouched and release any resources acquired by the provider. */
typedef xiaotai_err_t (*xiaotai_live_ui_provider_fn)(xiaotai_live_ui_provider_t *out);

/* [main] Process UI lifecycle. All four callbacks must be non-NULL.
 * Apply layout before startup, wait for the
 * first snapshot after successful startup (also for probes), then lend
 * tick to the foreground loop. Propagate snapshot errors or TIMEOUT.
 * Shutdown must stop ticks before surface uninstall even on failure. */
typedef struct {
    void (*layout)(bool portrait);
    xiaotai_err_t (*await_snapshot)(void);
    void (*tick)(void);
    void (*shutdown)(void);
} xiaotai_live_foreground_t;

/* --------------------------------------------------------- display & input */

/* Neutral key edge bits carried in xiaotai_live_input_t.keys (0: no key event).
 * L5 explicitly maps board input edges onto these bits so L1 depends only on
 * xiaotai/live_types.h and never includes hal.h. Covers all 7 standard
 * software-readable user keys (main, vol_up, vol_down, ptt, call, aux1, aux2). */
#define XIAOTAI_LIVE_KEY_PRESSED           (1U << 5)
#define XIAOTAI_LIVE_KEY_RELEASED          (1U << 6)
#define XIAOTAI_LIVE_KEY_VOL_UP_PRESSED    (1U << 7)
#define XIAOTAI_LIVE_KEY_VOL_UP_RELEASED   (1U << 8)
#define XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED  (1U << 9)
#define XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED (1U << 10)
#define XIAOTAI_LIVE_KEY_PTT_PRESSED       (1U << 11)
#define XIAOTAI_LIVE_KEY_PTT_RELEASED      (1U << 12)
#define XIAOTAI_LIVE_KEY_CALL_PRESSED      (1U << 13)
#define XIAOTAI_LIVE_KEY_CALL_RELEASED     (1U << 14)
#define XIAOTAI_LIVE_KEY_AUX1_PRESSED      (1U << 15)
#define XIAOTAI_LIVE_KEY_AUX1_RELEASED     (1U << 16)
#define XIAOTAI_LIVE_KEY_AUX2_PRESSED      (1U << 17)
#define XIAOTAI_LIVE_KEY_AUX2_RELEASED     (1U << 18)

/* Optional poll hint carried in xiaotai_live_input_t.keys only. A buffered
 * producer may set this alongside any edge bits when another sample is ready.
 * Consumers may poll again within a bounded input budget. Ignore this bit
 * when dispatching keys. Zero is the default for unbuffered inputs. */
#define XIAOTAI_LIVE_INPUT_MORE            (1U << 31)

/* Declared software-readable user key capability bits reported from L5 to L1
 * via xiaotai_live_display_t.declared_keys.
 * - 0U preserves legacy zero-initialized callers where key presence was not
 *   explicitly declared.
 * - XIAOTAI_LIVE_KEY_CAPS_EXPLICIT set with all CAP_* bits clear explicitly
 *   expresses a keyless board (keys: []).
 * - Any key not declared in declared_keys (when EXPLICIT is set) MUST have
 *   zero response in L1. */
#define XIAOTAI_LIVE_KEY_CAPS_EXPLICIT     (1U << 0)
#define XIAOTAI_LIVE_KEY_CAP_MAIN          (1U << 1)
#define XIAOTAI_LIVE_KEY_CAP_VOL_UP        (1U << 2)
#define XIAOTAI_LIVE_KEY_CAP_VOL_DOWN      (1U << 3)
#define XIAOTAI_LIVE_KEY_CAP_PTT           (1U << 4)
#define XIAOTAI_LIVE_KEY_CAP_CALL          (1U << 5)
#define XIAOTAI_LIVE_KEY_CAP_AUX1          (1U << 6)
#define XIAOTAI_LIVE_KEY_CAP_AUX2          (1U << 7)

/* Handle-less input sample copied by value from L5 to L1. */
typedef struct xiaotai_live_input {
    uint32_t keys;
    uint16_t x;
    uint16_t y;
    bool down;
} xiaotai_live_input_t;

/* Handle-less display and input value callbacks injected from L5 into L1.
 * L5 privately owns DMA buffers and consumes or copies the rgb565 buffer
 * before present() returns, never exposing display or touch handles.
 *
 * present(): synchronous strip flush of w * h RGB565 pixels at (x, y) with
 * h <= strip_rows. Returns XIAOTAI_ERR_INVALID_ARG on NULL rgb565, zero area,
 * or out-of-bounds/oversize strip; XIAOTAI_ERR_BUSY on temporary contention.
 * poll(): nonblocking sample copy into *out. Returns XIAOTAI_ERR_INVALID_ARG
 * on NULL out; errors leave *out untouched.
 * declared_keys: 0U for legacy zero-initialized callers, or
 * XIAOTAI_LIVE_KEY_CAPS_EXPLICIT ORed with the board's XIAOTAI_LIVE_KEY_CAP_*
 * bits (EXPLICIT alone means explicitly zero keys, i.e. keys: []). Undeclared
 * keys must remain unresponsive.
 * no_touch: false (zero-initialized default) preserves legacy behavior where
 * a non-NULL poll may report touch coordinates. true declares that the board
 * has no active touch input. L1 must then leave XIAOTAI_UI_SURFACE_HAS_TOUCH
 * unset even if poll is non-NULL for physical keys or display readiness. */
typedef struct xiaotai_live_display {
    uint16_t width;
    uint16_t height;
    uint16_t strip_rows;
    bool swap_bytes;
    xiaotai_err_t (*present)(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             const uint16_t *rgb565);
    xiaotai_err_t (*poll)(xiaotai_live_input_t *out);
    uint32_t declared_keys;
    bool no_touch;
} xiaotai_live_display_t;

/* -------------------------------------------------------- network snapshot */

/* Network bring-up fault while blocked, NONE otherwise (including ordinary
 * link loss). Keep values aligned with xiaotai_net_fault_t in L4a. */
typedef enum {
    XIAOTAI_LIVE_NET_FAULT_NONE = 0,
    XIAOTAI_LIVE_NET_FAULT_NO_LINK = 1,
    XIAOTAI_LIVE_NET_FAULT_UNSUPPORTED = 2,
    XIAOTAI_LIVE_NET_FAULT_BAD_IMAGE = 3,
    XIAOTAI_LIVE_NET_FAULT_INTERRUPTED = 4,
    XIAOTAI_LIVE_NET_FAULT_POWER_CYCLE = 5,
    XIAOTAI_LIVE_NET_FAULT_START = 6,
    XIAOTAI_LIVE_NET_FAULT_ERROR = 7,
} xiaotai_live_net_fault_t;

/* Read-only network state snapshot produced by L4a. Only L2 reads values and
 * projects them into the UI snapshot (xiaotai/ui_contract.h); disconnect
 * recovery and reconnect retries stay inside L4a.
 *
 * provisioning carries a xiaotai_ui_setup_state_t value. setup_name and
 * setup_address are UTF-8, NUL-terminated display strings with no credentials,
 * empty when setup is off. */
typedef struct xiaotai_live_network {
    uint32_t generation;
    bool up;
    bool ipv4;
    bool held;
    bool pending;
    uint8_t provisioning;
    char setup_name[XIAOTAI_LIVE_SETUP_NAME_MAX];
    char setup_address[XIAOTAI_LIVE_SETUP_ADDRESS_MAX];
    uint8_t net_fault; /* xiaotai_live_net_fault_t */
} xiaotai_live_network_t;

/* [any] Copy one consistent network state snapshot into *out without blocking.
 * Returns XIAOTAI_ERR_INVALID_ARG on NULL out, XIAOTAI_ERR_BUSY on contention.
 * Errors leave *out untouched. */
typedef xiaotai_err_t (*xiaotai_live_snapshot_fn)(xiaotai_live_network_t *out);

/* -------------------------------------------------------- media frame pump */

/* Generation-scoped L4a <-> L4b media frame pump control callbacks. L2 uses
 * these callbacks to start, stop and drain the pump by generation and never
 * includes cloud_media_bridge.h or media_frame.h.
 *
 * Contract invariants:
 *   - L4a locks the single active RTC session internally after rtc_start
 *     succeeds; raw session pointers are forbidden across this boundary.
 *   - The original business worker binds the media bridge once per generation
 *     g (nonzero, strictly monotonic).
 *   - An independent non-RTC-owner task pulls frames from L4b and delivers
 *     them; self-pumping on the RTC owner thread is forbidden.
 *   - stop(g) closes admission first and retries while XIAOTAI_ERR_BUSY until
 *     all in-flight frame borrows and callbacks have drained before returning
 *     XIAOTAI_OK.
 *   - Stale generations return XIAOTAI_ERR_INVALID_STATE; zero g returns
 *     XIAOTAI_ERR_INVALID_ARG. */
typedef struct xiaotai_live_pump {
    xiaotai_err_t (*start)(uint64_t g, uint8_t audio_stream, uint8_t video_stream);
    xiaotai_err_t (*stop)(uint64_t g);
} xiaotai_live_pump_t;

/* ------------------------------------------- static providers & installers */

/* Static boot provider table passed during startup assembly, following the
 * framework.h available_needs / xiaotai_framework_start pattern with no extra
 * registry.
 *
 * Caller initializes version to XIAOTAI_LIVE_ASSEMBLY_VERSION and size to
 * sizeof(xiaotai_live_providers_t). Consumers check the version and size
 * prefix before accessing other fields: XIAOTAI_ERR_INVALID_ARG on NULL,
 * XIAOTAI_ERR_NOT_SUPPORTED for another version, XIAOTAI_ERR_INVALID_SIZE for
 * wrong size.
 *
 * prepare(): [glue] runs once before xiaotai_framework_start(). Initializes
 * hardware capabilities, writes the board XIAOTAI_NEED_* mask into
 * *available_needs, and fills *out by value with display/input callbacks.
 * Keyed headless boards (keys without a display) keep out->poll != NULL with
 * present == NULL and geometry fields (width, height, strip_rows, swap_bytes)
 * cleared to 0; boards with neither display nor input clear present, poll and
 * geometry fields (width, height, strip_rows, swap_bytes) to 0, with
 * declared_keys set to XIAOTAI_LIVE_KEY_CAPS_EXPLICIT (explicitly zero keys,
 * i.e. keys: []) or 0U (legacy zero-initialized caller). Errors leave outputs
 * untouched. */
typedef struct xiaotai_live_providers {
    uint16_t version;
    uint16_t size;
    xiaotai_err_t (*prepare)(uint32_t *available_needs, xiaotai_live_display_t *out);
    xiaotai_live_snapshot_fn snapshot;
    xiaotai_live_pump_t pump;
} xiaotai_live_providers_t;

typedef enum {
    XIAOTAI_LIVE_BOOT_NET_PENDING = 0, /* startup has not resolved all necessary reads */
    XIAOTAI_LIVE_BOOT_NET_SAVED,       /* usable primary station record */
    XIAOTAI_LIVE_BOOT_NET_LAUNCHER,    /* read-only launcher fallback */
    XIAOTAI_LIVE_BOOT_NET_IMPORTED,    /* read-only import_space fallback */
    XIAOTAI_LIVE_BOOT_NET_NONE,        /* confirmed absence of an eligible source */
    XIAOTAI_LIVE_BOOT_NET_ERROR        /* storage, read or validation failure */
} xiaotai_live_boot_network_t;

/* ------------------------------------------------ borrowed live video frame */

/* Pure-value descriptor for one read-only borrowed RGB565 video frame passed
 * from the media pipeline to L1 UI renderers (app/status_panel and
 * app/companion_ui / app/ui_core) without exposing HAL, decoder, or media
 * handles.
 *
 * Ownership and geometry invariants:
 *   - pixels points to a read-only RGB565 buffer valid strictly until the
 *     matching xiaotai_live_video_source_t.release(ctx, frame) call returns.
 *     Callers must never modify pixels or retain the pointer past release().
 *   - size is the valid byte capacity of pixels and is at least
 *     (size_t)height * (size_t)stride_bytes.
 *   - width and height are the visible picture dimensions in pixels (> 0 for
 *     every frame returned by acquire()); stride_bytes is the row step in
 *     bytes (>= (uint32_t)width * 2U) to allow MCU-aligned decode buffers.
 *   - rotation_deg specifies the desired clockwise display rotation in degrees
 *     (0, 90, 180, or 270).
 *   - swap_bytes selects byte order: false for RGB565LE, true for RGB565BE.
 *   - sequence is a strictly monotonic nonzero frame sequence number; callers
 *     pass the previously consumed sequence as last_sequence to deduplicate.
 *   - token is an opaque provider return token passed back unchanged to
 *     release(). */
typedef struct xiaotai_live_video_frame {
    const uint8_t *pixels;
    size_t size;
    uint16_t width;
    uint16_t height;
    uint32_t stride_bytes;
    uint16_t rotation_deg;
    bool swap_bytes;
    uint32_t sequence;
    void *token;
} xiaotai_live_video_frame_t;

/* Nonblocking borrowed video frame source injected during startup assembly.
 *
 * Callback invariants:
 *   - acquire(ctx, last_sequence, out): nonblocking; never waits or blocks on
 *     the caller thread. When a decoded frame newer than last_sequence is
 *     available, fills *out by value and returns true. When no newer frame is
 *     ready, out is NULL, or no stream is active, returns false and leaves
 *     *out untouched. Every true return must be paired with exactly one
 *     release(ctx, out) call.
 *   - release(ctx, frame): nonblocking return of a previously borrowed frame
 *     lease (frame->token unchanged). Before closing or destroying backing
 *     buffers, the provider must wait until all borrowed frames are returned
 *     so zero use-after-free can occur. */
typedef struct xiaotai_live_video_source {
    void *ctx;
    bool (*acquire)(void *ctx, uint32_t last_sequence, xiaotai_live_video_frame_t *out);
    void (*release)(void *ctx, const xiaotai_live_video_frame_t *frame);
} xiaotai_live_video_source_t;

/* [renderer] Read the displayed downlink's media generation from L2 at
 * exactly xiaotai_ui_snapshot_t.revision. Use the displayed session's
 * nonzero call.generation (view=false) or view.generation (view=true)
 * ONLY to identify the business session here. Neither is a media ID.
 * L2 atomically validates revision, kind and active downlink ownership,
 * then copies the actual nonzero generation used to prepare that media
 * session. Rebinding or removing the downlink advances snapshot.revision
 * even when the business generation stays unchanged. No I/O or waiting.
 * NULL output or zero business generation: INVALID_ARG. Stale revision,
 * inactive or mismatched session or no downlink: INVALID_STATE. Contention:
 * BUSY. Only OK writes *out. On any error hide the picture and retry
 * from a fresh snapshot. Never pass a guessed generation to copy. */
typedef xiaotai_err_t (*xiaotai_live_video_generation_fn)(
    uint64_t revision, bool view, uint64_t business_generation, uint64_t *out);

/* [renderer] One task, at most once per refresh. Copy a complete picture.
 * Use XIAOTAI_OK and XIAOTAI_ERR_* below (XIAOTAI_FAIL for provider failure).
 * No SDK, device, decoder or loan handles. No I/O, waiting for a frame or
 * retaining any pointer. The sole geometry is dst's visible width/height.
 * Apply clockwise quarter turns (0..3), then preserve aspect: cover crops at
 * the center, otherwise letterbox with black. Never touch stride padding.
 * Only XRGB8888 (B,G,R,X) is defined here. A zero stride means 4 * width.
 * Require nonzero dimensions, a writable pixel buffer, zero reserved bytes,
 * stride >= 4 * width and size_bytes >= stride * height using wide arithmetic.
 * Both pixels and effective stride must be 4-byte aligned (INVALID_ARG).
 *
 * generation is the nonzero media generation just returned by the
 * generation callback for this snapshot. Recheck it each refresh. A
 * reconnect can change it without a new business session. *sequence is zero
 * for the first copy or after any layout/rotation/fit change, otherwise the
 * last returned value for this generation and layout. On OK fill every visible
 * pixel and return a nonzero sequence and *visible. A newer frame or explicit
 * clear advances sequence without reuse in that generation. A clear is black
 * with visible=false. A new layout may redraw the same frame. Never return
 * an image from the previous generation or layout.
 *
 * INVALID_ARG: NULL, zero generation, invalid rotation or malformed buffer.
 * NOT_SUPPORTED: unsupported format or geometry. INVALID_STATE: stale or
 * inactive generation. BUSY: contention, unchanged frame or layout pending.
 * XIAOTAI_FAIL: provider error. Errors preserve all outputs and pixels. Suppress any
 * cached image on generation/layout changes or errors other than BUSY. */
typedef xiaotai_err_t (*xiaotai_live_video_copy_fn)(
    uint64_t generation, const xiaotai_ui_surface_buffer_t *dst,
    uint8_t quarter_turns, bool cover, uint64_t *sequence, bool *visible);

#ifdef __cplusplus
}
#endif
