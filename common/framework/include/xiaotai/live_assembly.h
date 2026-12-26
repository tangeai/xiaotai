// SPDX-License-Identifier: MIT
#pragma once
/* Minimal neutral boot-assembly contract for live products.
 *
 * Pure value declarations, synchronous copies and read-only frame leases:
 * no peripheral, vendor SDK, HAL, or RTC handles cross this boundary.
 * Follows the static startup assembly pattern of xiaotai/framework.h
 * (modules, applications, available_needs and xiaotai_framework_start)
 * without adding a separate service registry.
 *
 * Task tags follow xiaotai/framework.h ([glue], [init], [owner], [any]).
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

/* --------------------------------------------------------- display & input */

/* Neutral key edge bits carried in xiaotai_live_input_t.keys (0: no key event).
 * L5 explicitly maps board input edges onto these bits so L1 depends only on
 * xiaotai/live_assembly.h and never includes hal.h. Covers all 7 standard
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
 * keys must remain unresponsive. */
typedef struct xiaotai_live_display {
    uint16_t width;
    uint16_t height;
    uint16_t strip_rows;
    bool swap_bytes;
    xiaotai_err_t (*present)(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             const uint16_t *rgb565);
    xiaotai_err_t (*poll)(xiaotai_live_input_t *out);
    uint32_t declared_keys;
} xiaotai_live_display_t;

/* -------------------------------------------------------- network snapshot */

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

/* [glue] Single-shot assembly injection of L4a network snapshot and media
 * frame pump callbacks into L2 before xiaotai_framework_start(). Copies
 * snapshot and *pump by value without retaining caller pointers. Returns
 * XIAOTAI_ERR_INVALID_ARG on NULL snapshot, NULL pump or NULL pump callbacks;
 * XIAOTAI_ERR_INVALID_STATE on repeat install or after framework startup. */
xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot,
                                            const xiaotai_live_pump_t *pump);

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

/* [any] Default L4a read-only network state snapshot provider matching
 * xiaotai_live_snapshot_fn. Copies one consistent network state snapshot into
 * *out by value without blocking. Returns XIAOTAI_ERR_INVALID_ARG on NULL out,
 * XIAOTAI_ERR_BUSY on contention; errors leave *out untouched. */
xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *out);

/* Optional multi-profile extension to the live network provider. Only
 * link these calls when both the local controls and the network provider
 * support saved profiles. Reuse the value types in ui_contract.h without
 * exposing the driver ABI or giving the provider any UI entry points.
 * The business owner authorizes local requests and publishes UI revisions.
 * Read on entry and on net.profiles, net.state and net.signal notifications.
 * Never put a credential in a notification, snapshot or intent. */
struct xiaotai_ui_network_view_value;
struct xiaotai_ui_wifi_view_value;
struct xiaotai_ui_wifi_row_value;
struct xiaotai_ui_wifi_profile_value;

/* [owner] Copy cached profile results and station address information.
 * Do not wait for the radio. Leave submission_error, signal_bars,
 * cloud_connected, time_synced and service_host zero for the owner.
 * [any] Fetch a single row using the nonzero list_revision of that copy.
 * Null output or zero row revision: INVALID_ARG. Contention: BUSY.
 * Service stopped or stale row: INVALID_STATE. No such index: NOT_FOUND.
 * Leave all outputs untouched on error. No keys in either result. */
xiaotai_err_t xiaotai_net_live_profiles(struct xiaotai_ui_wifi_view_value *profiles,
                                        struct xiaotai_ui_network_view_value *link);
xiaotai_err_t xiaotai_net_live_profile_row(uint64_t revision, uint16_t index,
                                           struct xiaotai_ui_wifi_row_value *out);

/* [owner] Admit a scan with (0, 0, NULL). Otherwise pass the exact list
 * revision, a WIFI_PROFILE value (JOIN, REUSE or FORGET) and the corresponding
 * borrowed profile from ui_contract.h. Only a hidden JOIN permits zero
 * revision. Check both SSID and security, and require explicit confirmation
 * to forget the current network. Copy only the fields needed by the worker
 * before return and wipe temporary key material on every path. The caller
 * wipes its own copy. OK means accepted, not completed. Invalid combination:
 * INVALID_ARG. Stale selection: INVALID_STATE. Queue full: BUSY. Report
 * completion through the existing profile sequences and net.profiles.
 * Retry uses the network engine's normal recovery and fault policy. */
xiaotai_err_t xiaotai_net_live_profile_submit(uint64_t revision, uint32_t value,
                                              const struct xiaotai_ui_wifi_profile_value *profile);
xiaotai_err_t xiaotai_net_live_retry(void);

/* [init] On the owner after network init and before network start. Copy
 * the immutable result captured by network init, without blocking, reading
 * storage again or consulting mutable worker state. Repeated calls in this
 * window are idempotent and do not consume the result.
 * Only the application's configured primary station store counts. Neither
 * a launcher fallback nor a later import_space lookup (including wifi_cfg)
 * nor later provisioning changes it. XIAOTAI_OK writes true for a usable
 * saved record, false only for confirmed absence in the primary store.
 * NULL returns XIAOTAI_ERR_INVALID_ARG; before initialization or after reset
 * return XIAOTAI_ERR_INVALID_STATE. Propagate storage/validation failures.
 * Errors leave *out untouched and mean unknown, never absence. */
xiaotai_err_t xiaotai_net_live_boot_wifi_saved(bool *out);

typedef enum {
    XIAOTAI_LIVE_BOOT_NET_PENDING = 0, /* startup has not resolved all necessary reads */
    XIAOTAI_LIVE_BOOT_NET_SAVED,       /* usable primary station record */
    XIAOTAI_LIVE_BOOT_NET_LAUNCHER,    /* read-only launcher fallback */
    XIAOTAI_LIVE_BOOT_NET_IMPORTED,    /* read-only import_space fallback */
    XIAOTAI_LIVE_BOOT_NET_NONE,        /* confirmed absence of an eligible source */
    XIAOTAI_LIVE_BOOT_NET_ERROR        /* storage, read or validation failure */
} xiaotai_live_boot_network_t;

/* [any] Nonblocking, atomic observation of the automatic reconnect source
 * for this boot. No I/O, credentials, write-back or consumption. Unlike
 * boot_wifi_saved, this includes fallback selection on the network worker
 * after driver start. Before initialization, after reset and while awaiting
 * selection return PENDING. Publish one terminal result per boot.
 *
 * Prefer the primary record; only on confirmed absence consider the
 * launcher, then the configured import. A forget or provisioning flag
 * suppressing fallback excludes that source. A failed required read is
 * ERROR, never absence. Neither link success/failure nor later provisioning,
 * forgetting or reconnecting changes the frozen result. */
xiaotai_live_boot_network_t xiaotai_net_live_boot_network(void);

/* [glue] Export L4a generation-scoped media frame pump callbacks into *out by
 * value before xiaotai_framework_start(), without exposing raw sessions or
 * bridge handles. Returns XIAOTAI_ERR_INVALID_ARG on NULL out; errors leave
 * *out untouched. */
xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out);

/* [glue] L4a production network module descriptor provider. Internally wraps
 * xiaotai_net_configure() and xiaotai_engine_net_init/start, filling *out by
 * value before xiaotai_framework_start(). Returns XIAOTAI_ERR_INVALID_ARG on
 * NULL out; errors leave *out untouched. */
xiaotai_err_t xiaotai_net_live_module(const char *url, xiaotai_module_t *out);

/* [glue] L1 app/status_panel production UI application descriptor provider.
 * Wraps live_screen binding and poll/render stepping, filling *out by value
 * before xiaotai_framework_start(). Returns XIAOTAI_ERR_INVALID_ARG on NULL
 * out; errors leave *out untouched. */
xiaotai_err_t xiaotai_live_ui_app(xiaotai_application_t *out);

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

/* [glue] Pure value check and default selection. NULL input requests defaults.
 * A supplied record (even if otherwise zero) requires both prefix fields.
 * Check the count before indexing. Only OK writes *out. No callbacks run. */
static inline xiaotai_err_t xiaotai_live_options_resolve(
    const xiaotai_live_options_t *options, xiaotai_live_options_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_live_options_t value = {
        XIAOTAI_LIVE_OPTIONS_VERSION, sizeof(xiaotai_live_options_t), NULL, NULL, 0
    };
    if (options) {
        if (options->version != XIAOTAI_LIVE_OPTIONS_VERSION) return XIAOTAI_ERR_NOT_SUPPORTED;
        if (options->size != sizeof(value)) return XIAOTAI_ERR_INVALID_SIZE;
        if (options->module_count > XIAOTAI_FRAMEWORK_MAX_MODULES) return XIAOTAI_ERR_INVALID_SIZE;
        if ((options->modules == NULL) != (options->module_count == 0)) return XIAOTAI_ERR_INVALID_ARG;
        for (size_t i = 0; i < options->module_count; ++i) {
            const xiaotai_module_t *module = options->modules[i];
            if (!module || !module->name || !module->name[0]) return XIAOTAI_ERR_INVALID_ARG;
        }
        value = *options;
    }
    if (!value.ui_app) value.ui_app = xiaotai_live_ui_app;
    *out = value;
    return XIAOTAI_OK;
}

/* [glue] Optional, once before xiaotai_app_start. Copy the resolved value
 * on success (NULL explicitly installs defaults). The module pointer array,
 * descriptors and referenced data must remain valid and immutable through
 * framework shutdown. Return resolve errors, INVALID_SIZE if the combined
 * module table exceeds XIAOTAI_FRAMEWORK_MAX_MODULES, or INVALID_STATE for
 * repeat or late installation. Failure leaves the selection unchanged. */
xiaotai_err_t xiaotai_live_options_install(const xiaotai_live_options_t *options);

/* [glue] L1 app/desk_console production console application descriptor
 * provider. Wraps live_commands execution entry, filling *out by value before
 * xiaotai_framework_start(). Returns XIAOTAI_ERR_INVALID_ARG on NULL out;
 * errors leave *out untouched. */
xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out);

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

/* [glue] Export the media pipeline's nonblocking borrowed live video frame
 * source into *out by value before xiaotai_framework_start(), without exposing
 * media or decoder handles. Targets without downlink video decoding may return
 * XIAOTAI_ERR_NOT_SUPPORTED (leaving *out untouched) or provide a source whose
 * acquire() returns false when no video is active. Returns
 * XIAOTAI_ERR_INVALID_ARG on NULL out; errors leave *out untouched. */
xiaotai_err_t xiaotai_media_live_video_source_get(xiaotai_live_video_source_t *out);

/* ----------------------------- optional surface presentation at live startup
 *
 * Keep xiaotai_live_display_t, xiaotai_live_video_source_t and their zero
 * initializers unchanged. Only assemblies selecting a surface need to
 * link the calls below. Do not call them on a headless or strip-only
 * target. Use the same input poll and key mask from xiaotai_live_ui_install.
 *
 * [glue] After successful hardware prepare, on the rendering task. Open once
 * before installing the UI. OK (0) returns a value copy of the surface.
 * NULL, absent, busy or failed devices return a negative surface status and
 * leave *out untouched. Only a successful opener closes it, on the same
 * task after quiescing the renderer (also on later startup failure). Close
 * with no ownership is a no-op. Never retain a callback beyond close.
 * On any later startup failure also quiesce the renderer, call
 * xiaotai_live_ui_surface_uninstall(), then close. No renderer callbacks,
 * including video reads, after close. */
int xiaotai_live_surface_open(xiaotai_ui_surface_t *out);
void xiaotai_live_surface_close(void);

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

/* Optional L2 provider. [glue] Bind with the media provider below.
 * [renderer] Invoke through the installed generation callback. */
xiaotai_err_t xiaotai_live_business_video_generation(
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

/* Optional media provider. [glue] Bind both callbacks by value or two
 * NULLs for a display without video. [renderer] Invoke through the
 * installed copy callback. */
xiaotai_err_t xiaotai_media_live_video_copy(
    uint64_t generation, const xiaotai_ui_surface_buffer_t *dst,
    uint8_t quarter_turns, bool cover, uint64_t *sequence, bool *visible);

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

/* [glue] Optional pure-value 2D hardware acceleration registration (e.g.,
 * RGB565 scale/rotate/fill) shared from L5 boot preparation to L1 UI
 * renderers without exposing HAL or chip handles.
 *
 * Ownership and lifetime:
 *   - Copies *accel by value and never retains the caller's accel pointer.
 *   - ctx is owned by the provider and must remain valid throughout the entire
 *     active lifetime of the framework. The provider must not destroy ctx
 *     until the framework has stopped, all rendering consumers are quiesced,
 *     and xiaotai_live_accel_register(NULL, NULL) has cleared the binding.
 *   - Consumers must never invoke previously copied callbacks or ctx across
 *     framework stop or unbind.
 *
 * Concurrency and ISR boundary:
 *   - Registered fill/blit callbacks must be internally thread-safe (e.g.,
 *     serialized internally to support concurrent task callers).
 *   - Do not call register(), get(), fill(), or blit() from an interrupt
 *     context (ISR).
 *
 * Re-registration, failure preservation, and clearing:
 *   - Must be called while the framework is inactive; returns
 *     XIAOTAI_ERR_INVALID_STATE when xiaotai_framework_active() is true.
 *   - Calling register() again with non-NULL callbacks while inactive
 *     overwrites the previous binding. Any failed call leaves the existing
 *     binding completely unchanged.
 *   - Passing (NULL, ctx) or cleared callbacks ({NULL, NULL}, ctx) (even with
 *     a non-NULL ctx) ignores the supplied ctx, clears the binding, zeroes
 *     the stored ctx, and leaves L1 on portable software rendering.
 *
 * [any] (non-ISR) xiaotai_live_accel_get() atomically copies the bound
 * callbacks into *out (and *out_ctx when non-NULL) without blocking. If out
 * is NULL, it zeroes *out_ctx (when non-NULL) and returns false. When
 * unbound, it zeroes *out (and *out_ctx when non-NULL) and returns false. */
xiaotai_err_t xiaotai_live_accel_register(const xiaotai_ui_surface_accel_t *accel, void *ctx);
bool xiaotai_live_accel_get(xiaotai_ui_surface_accel_t *out, void **out_ctx);

#ifdef __cplusplus
}
#endif
