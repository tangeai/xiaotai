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

typedef struct {
    char version[24]; /* Complete NUL-terminated 3.0.x version. */
    uint32_t build_number; /* Positive. */
} xiaotai_ota_release_t;

typedef enum {
    XIAOTAI_OTA_BOOT_UNKNOWN = 0, /* invalid, unreadable or ambiguous evidence */
    XIAOTAI_OTA_BOOT_UNSUPPORTED,
    XIAOTAI_OTA_BOOT_NORMAL,
    XIAOTAI_OTA_BOOT_TRIAL_PENDING,
    XIAOTAI_OTA_BOOT_TRIAL_CONFIRMED,
    XIAOTAI_OTA_BOOT_ROLLED_BACK
} xiaotai_ota_boot_result_t;

/* Optional companion to the writer, not an extension of its ABI. Both
 * calls are synchronous and serialized with the writer on a dedicated
 * internal-stack worker. No slot selection, confirmation, rollback or
 * restart. No storage access by the UI or framework dispatcher. */
typedef struct {
    /* Read-only result for this boot. Supply the running release, not a
     * downloaded candidate. Query before any new update, then at most once
     * per second while waiting for the trial decision. NULL or invalid
     * release: UNKNOWN. No dual-slot observation capability: UNSUPPORTED.
     *
     * A running trial remains PENDING even without a handoff marker or if
     * confirmation fails. Correlate the matching target slot and release
     * with an observed trial before recording that trial as seen. Only a
     * verified transition from that trial to valid in this boot confirms
     * it. Only a return to the recorded source with the matching target
     * rejected or aborted and a reliable trial-seen marker proves rollback.
     *
     * Consume a terminal marker durably before exposing the result; latch
     * it in memory for repeated reads during this boot. The first reliable
     * consumption may follow a power loss. If cleanup fails or evidence is
     * stale or inconclusive, report UNKNOWN, never infer success or rollback
     * from a valid slot, an old rejection or a pre-stage record. A stable
     * boot without a marker is NORMAL. A new check replaces the displayed
     * result without requiring the UI to acknowledge it. */
    xiaotai_ota_boot_result_t (*read)(const xiaotai_ota_release_t *running);

    /* Best-effort observation only: once after verification, just before
     * stage, under the same grant. Keep at most one fixed-size record:
     * source and target slot IDs, candidate release and marker state
     * (prepared or trial seen). No addresses, credentials, signatures,
     * digests or business identities. Never retain the caller's pointer.
     * NULL/invalid input: INVALID_ARG; wrong transaction or phase:
     * INVALID_STATE. Propagate storage errors for diagnostics. Failure
     * must not block installation, consume the transaction or change the
     * writer's outcome. A failed stage or abort cannot establish a trial. */
    xiaotai_err_t (*record)(xiaotai_ota_txn_t *txn, const xiaotai_ota_release_t *candidate);
} xiaotai_ota_observer_t;

/* Assembly only. Inject this static read-only table or NULL if absent;
 * builds without a provider do not reference this symbol. */
const xiaotai_ota_observer_t *xiaotai_hal_ota_observer(void);

#ifdef __cplusplus
}
#endif
