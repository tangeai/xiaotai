// SPDX-License-Identifier: MIT
#pragma once
/* Frozen compatibility declarations (ADR 0006). New callers use provider
 * headers. Never forward them here, even under conditional compilation. */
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

/* Optional L2 provider. [glue] Bind with the media provider below.
 * [renderer] Invoke through the installed generation callback. */
xiaotai_err_t xiaotai_live_business_video_generation(
    uint64_t revision, bool view, uint64_t business_generation, uint64_t *out);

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
