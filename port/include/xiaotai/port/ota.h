// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_OTA_API_VERSION_MAJOR 1U
#define XIAOTAI_OTA_API_VERSION_MINOR 1U
#define XIAOTAI_OTA_API_VERSION_PATCH 0U

#define XIAOTAI_OTA_ROLLBACK 1U
#define XIAOTAI_OTA_SLOT_BYTES 2U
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

#ifdef __cplusplus
}
#endif
