// SPDX-License-Identifier: MIT
#pragma once
/* Minimal neutral boot-assembly contract for live products.
 *
 * Pure value declarations only: no opaque pointers, no peripheral/SDK/RTC
 * handles and no raw media frame pointers. Follows the static startup assembly
 * pattern of xiaotai/framework.h (modules, applications, available_needs and
 * xiaotai_framework_start) without adding a separate service registry.
 *
 * Task tags follow xiaotai/framework.h ([glue], [owner], [any]). */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "xiaotai/framework.h"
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
/* Optional hint for a buffered input source. Does not represent a key. */
#define XIAOTAI_LIVE_INPUT_MORE           (1U << 31)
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

/* [glue] L1 app/desk_console production console application descriptor
 * provider. Wraps live_commands execution entry, filling *out by value before
 * xiaotai_framework_start(). Returns XIAOTAI_ERR_INVALID_ARG on NULL out;
 * errors leave *out untouched. */
xiaotai_err_t xiaotai_live_console_app(xiaotai_application_t *out);

/* Optional main-task renderer. The glue owns surface lifetime and brightness.
 * Input still uses the live display poll callback. An RGB565 presenter is
 * not required for a native surface. No handles cross into the UI. */
struct xiaotai_ui_surface;
int xiaotai_live_surface_open(struct xiaotai_ui_surface *out);
void xiaotai_live_surface_close(void);
int xiaotai_live_device_recover(void);
int xiaotai_live_render_owner(void);
uint64_t xiaotai_live_millis(void);
int app_ui_start(const struct xiaotai_ui_surface *surface, const xiaotai_live_display_t *input);
unsigned app_ui_tick(void);
void app_ui_stop(void);
int xt_console_request(const char *command, long pid, char *reply, size_t capacity);

#ifdef __cplusplus
}
#endif
