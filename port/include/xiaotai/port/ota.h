// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_OTA_API_VERSION_MAJOR 1U
#define XIAOTAI_OTA_API_VERSION_MINOR 2U
#define XIAOTAI_OTA_API_VERSION_PATCH 0U

#define XIAOTAI_OTA_ROLLBACK 1U
#define XIAOTAI_OTA_SLOT_BYTES 2U
#define XIAOTAI_OTA_OBSERVE 4U
#define XIAOTAI_OTA_STABLE 0U
#define XIAOTAI_OTA_PENDING 1U
#define XIAOTAI_OTA_TRIAL 2U
#define XIAOTAI_OTA_REVERTING 3U

typedef struct xiaotai_ota xiaotai_ota_t;

/* Only the inactive slot. Verify before staging for the next boot.
 * Stage and abort consume the handle on success. No implicit reboot. */
typedef struct {
    xiaotai_err_t (*begin)(uint32_t image_bytes, const uint8_t sha256[32], xiaotai_ota_t **out);
    xiaotai_err_t (*write)(xiaotai_ota_t *, uint32_t offset, const uint8_t *data,
                           uint32_t bytes, uint32_t timeout_ms);
    xiaotai_err_t (*verify)(xiaotai_ota_t *, uint32_t timeout_ms);
    xiaotai_err_t (*stage)(xiaotai_ota_t *);
    xiaotai_err_t (*abort)(xiaotai_ota_t *);
    xiaotai_err_t (*state)(uint32_t *state);
    xiaotai_err_t (*confirm)(void);
    xiaotai_err_t (*rollback)(void);
} xiaotai_ota_ops_t;

/* Optional v1.1 suffix. Check minor >= 1, XIAOTAI_OTA_SLOT_BYTES and
 * ops_size covering this table before touching slot_bytes. The capability
 * limit remains the maximum bytes per write, not the inactive slot size. */
typedef struct {
    xiaotai_ota_ops_t ota;
    /* Read-only on a blocking task with an internal RAM stack. Return the
     * positive runtime byte capacity of the actual inactive application
     * slot. No reservation or erase. No alternate slot: NOT_SUPPORTED.
     * NULL output: INVALID_ARG. On any failure zero a non-NULL output.
     * This snapshot grants no admission: begin must recheck the slot. */
    xiaotai_err_t (*slot_bytes)(uint32_t *out);
} xiaotai_ota_slot_ops_t;

/* Per-slot metadata, distinct from state(). Zero is never positive evidence. */
#define XIAOTAI_OTA_SLOT_ID_INVALID 0U
#define XIAOTAI_OTA_RAW_READ_FAILED 0U
#define XIAOTAI_OTA_RAW_NO_ENTRY 1U
#define XIAOTAI_OTA_RAW_UNDEFINED 2U
#define XIAOTAI_OTA_RAW_NEW 3U
#define XIAOTAI_OTA_RAW_PENDING_VERIFY 4U
#define XIAOTAI_OTA_RAW_VALID 5U
#define XIAOTAI_OTA_RAW_INVALID 6U
#define XIAOTAI_OTA_RAW_ABORTED 7U

/* Fixed-size value. Opaque non-sensitive IDs, stable across reboots for
 * the same layout, never hardware addresses. Running and other are distinct
 * and nonzero. The configured next boot slot must be one of the two. */
typedef struct {
    uint32_t running_id;
    uint32_t selected_id;
    uint32_t other_id;
    uint32_t running_state;
    uint32_t other_state;
} xiaotai_ota_observation_t;

/* Optional v1.2 suffix. Require minor >= 2, XIAOTAI_OTA_OBSERVE, full
 * ops_size and non-NULL observe. Neither slot_bytes nor rollback required. */
typedef struct {
    xiaotai_ota_slot_ops_t slot;
    /* Synchronous read only, on a blocking task with an internal RAM stack.
     * Never select, confirm or roll back. OK returns one coherent snapshot;
     * unreadable/unrecognized metadata is RAW_READ_FAILED for that slot,
     * not NO_ENTRY or UNDEFINED. Never infer outcomes from missing evidence.
     * NULL: INVALID_ARG. No dual-slot support: NOT_SUPPORTED. Unreliable
     * IDs or inconsistent snapshot: XIAOTAI_FAIL. Zero non-NULL out on error. */
    xiaotai_err_t (*observe)(xiaotai_ota_observation_t *out);
} xiaotai_ota_observe_ops_t;

#ifdef __cplusplus
}
#endif
