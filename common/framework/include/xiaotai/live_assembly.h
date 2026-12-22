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
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_LIVE_ASSEMBLY_VERSION 1U
#define XIAOTAI_LIVE_SETUP_NAME_MAX 33U    /* includes NUL */
#define XIAOTAI_LIVE_SETUP_ADDRESS_MAX 48U /* includes NUL */

/* --------------------------------------------------------- display & input */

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
 * on NULL out; errors leave *out untouched. */
typedef struct xiaotai_live_display {
    uint16_t width;
    uint16_t height;
    uint16_t strip_rows;
    bool swap_bytes;
    xiaotai_err_t (*present)(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                             const uint16_t *rgb565);
    xiaotai_err_t (*poll)(xiaotai_live_input_t *out);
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
 * *available_needs, and fills *out with display/input callbacks (zeroed when
 * headless). Errors leave outputs untouched. */
typedef struct xiaotai_live_providers {
    uint16_t version;
    uint16_t size;
    xiaotai_err_t (*prepare)(uint32_t *available_needs, xiaotai_live_display_t *out);
    xiaotai_live_snapshot_fn snapshot;
    xiaotai_live_pump_t pump;
} xiaotai_live_providers_t;

/* [glue] Single-shot assembly injection of L5 display/input value callbacks
 * into L1 before xiaotai_framework_start(). Copies *display by value without
 * retaining the caller pointer. Returns XIAOTAI_ERR_INVALID_ARG on NULL or
 * inconsistent geometry/callbacks, XIAOTAI_ERR_INVALID_STATE on repeat install
 * or after framework startup. */
xiaotai_err_t xiaotai_live_ui_install(const xiaotai_live_display_t *display);

/* [glue] Single-shot assembly injection of L4a network snapshot and media
 * frame pump callbacks into L2 before xiaotai_framework_start(). Copies
 * snapshot and *pump by value without retaining caller pointers. Returns
 * XIAOTAI_ERR_INVALID_ARG on NULL snapshot, NULL pump or NULL pump callbacks;
 * XIAOTAI_ERR_INVALID_STATE on repeat install or after framework startup. */
xiaotai_err_t xiaotai_live_business_install(xiaotai_live_snapshot_fn snapshot,
                                            const xiaotai_live_pump_t *pump);

#ifdef __cplusplus
}
#endif
