// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"
#include "xiaotai/port/sys.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_HASH_API_VERSION_MAJOR 1U
#define XIAOTAI_HASH_API_VERSION_MINOR 0U
#define XIAOTAI_HASH_API_VERSION_PATCH 0U
#define XIAOTAI_HASH_SHA256 1U

typedef struct xiaotai_hash xiaotai_hash_t;

/* Optional XIAOTAI_CHIP_HASH v1. All four operations and the SHA256 feature
 * are required. limit is the positive byte limit of one update. Missing
 * support means NOT_SUPPORTED, never skip verification. The one-shot
 * xiaotai_sha256 contract is independent and unchanged.
 *
 * Synchronous on a non-real-time task allowed to block, never in an ISR.
 * One owner serializes a handle; no copies, concurrent calls or reentry.
 * Buffers are disjoint and borrowed for one call. No pointer is retained.
 * Memory use is bounded independently of the total input length.
 *
 * begin requires owner != NULL and *owner == NULL. On success it transfers
 * a new SHA-256 context. On failure it releases partial resources without
 * changing *owner (NO_MEM for allocation, BUSY for contention).
 * update appends in order. Zero bytes is a no-op and permits NULL data.
 * Reject a block above limit or an unrepresentable total with INVALID_SIZE.
 * An update failure on a live handle poisons it: abort instead of retrying.
 *
 * finish returns the 32 raw bytes for all updates (also the empty input).
 * On any failure, zero all 32 bytes of a non-NULL out. Both finish and
 * abort consume a live handle, release it and set *owner = NULL even on
 * error, including a NULL finish output or a poisoned context.
 * NULL owner, missing output or nonempty NULL input: INVALID_ARG. Missing,
 * consumed or poisoned handle (except abort), or begin on a live owner:
 * INVALID_STATE. Other backend errors: XIAOTAI_FAIL. */
typedef struct {
    xiaotai_err_t (*begin)(xiaotai_hash_t **owner);
    xiaotai_err_t (*update)(xiaotai_hash_t *handle, const void *data, uint32_t bytes);
    xiaotai_err_t (*finish)(xiaotai_hash_t **owner, uint8_t out[XIAOTAI_SHA256_BYTES]);
    xiaotai_err_t (*abort)(xiaotai_hash_t **owner);
} xiaotai_hash_ops_t;

#ifdef __cplusplus
}
#endif
