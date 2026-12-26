// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include "xiaotai/port/err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct xiaotai_ota_txn xiaotai_ota_txn_t;

typedef struct {
    uint32_t max_image_bytes;
    uint32_t max_chunk_bytes;
} xiaotai_ota_writer_caps_t;

typedef struct {
    uint32_t image_bytes;
    uint8_t sha256[32]; /* Raw digest of the exact image, not hex text. */
} xiaotai_ota_image_t;

/* Synchronous, serialized on one dedicated worker with an internal RAM
 * stack. Never call from the framework dispatcher, an ISR or an asynchronous
 * transport task. A synchronous chunk sink on that same worker may write.
 * Inputs are borrowed only until return, including on timeout.
 * NULL arguments: XIAOTAI_ERR_INVALID_ARG; wrong phase: XIAOTAI_ERR_INVALID_STATE.
 * A timeout is XIAOTAI_ERR_TIMEOUT, not permission to race an in-flight call.
 * Zero budget permits no blocking I/O; UINT32_MAX means no deadline.
 *
 * From begin through cleanup, hold the same ready maintenance grant. On
 * cancellation or any transaction error, drain outstanding work and abort
 * the live transaction. Only successful stage or abort consumes it; discard
 * the pointer immediately. On abort failure retain ownership and the grant,
 * report cleanup failure and retry only abort. Never reboot implicitly. */
typedef struct xiaotai_ota_writer {
    /* Read-only preflight, no maintenance grant or reservation. Require
     * trial rollback and a supported runtime capacity query. Query the
     * actual inactive capacity at runtime, never infer it from the per-write
     * limit. Unsupported or no alternate image: XIAOTAI_ERR_NOT_SUPPORTED,
     * both limits zero. Clear both on any failure. Before download require
     * XIAOTAI_OK, both limits positive and 0 < image_bytes <= max_image_bytes. */
    xiaotai_err_t (*query)(xiaotai_ota_writer_caps_t *out);

    /* Recheck capacity before modifying only the inactive image. Copy the
     * descriptor and return one owned transaction. Reject concurrent begin
     * with XIAOTAI_ERR_BUSY and invalid lengths with XIAOTAI_ERR_INVALID_SIZE.
     * On failure unwind internally and set *out to NULL when out is valid. */
    xiaotai_err_t (*begin)(const xiaotai_ota_image_t *image, xiaotai_ota_txn_t **out);

    /* Offset starts at zero and must equal the number of bytes accepted.
     * Reject gaps/replays (INVALID_STATE) and empty, over-limit or beyond-end
     * chunks (INVALID_SIZE). Success accepts all bytes; never replay on error. */
    xiaotai_err_t (*write)(xiaotai_ota_txn_t *txn, uint32_t offset, const uint8_t *data,
                           uint32_t bytes, uint32_t timeout_ms);

    /* Only after the exact length: validate image and platform policy and
     * compare readback against the copied SHA-256 (XIAOTAI_ERR_INVALID_CRC
     * on mismatch). No further writes. */
    xiaotai_err_t (*verify)(xiaotai_ota_txn_t *txn, uint32_t timeout_ms);

    /* Require successful readback and independent caller confirmation of
     * download integrity before selecting the next boot image. */
    xiaotai_err_t (*stage)(xiaotai_ota_txn_t *txn);
    xiaotai_err_t (*abort)(xiaotai_ota_txn_t *txn);
} xiaotai_ota_writer_t;

/* Assembly only: inject this borrowed static table (all callbacks required)
 * or NULL for unavailable. Builds without a provider inject NULL without
 * referencing this symbol. Consumers use only the injected table. */
const xiaotai_ota_writer_t *xiaotai_hal_ota_writer(void);

#ifdef __cplusplus
}
#endif
