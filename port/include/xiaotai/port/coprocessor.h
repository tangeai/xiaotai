// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_COPROCESSOR_API_VERSION_MAJOR 1U
#define XIAOTAI_COPROCESSOR_API_VERSION_MINOR 0U
#define XIAOTAI_COPROCESSOR_API_VERSION_PATCH 0U

/* Optional, single boot-managed link. This bit requires both operations.
 * limit is the maximum bytes per text field, including the terminating NUL. */
#define XIAOTAI_COPROCESSOR_IDENTITY 1U

/* Caller initializes struct_size and four distinct writable buffers, each
 * of capacity bytes. Reject short prefixes or insufficient space with
 * INVALID_SIZE. No truncation. Only text and the raw SHA-256 are outputs. */
typedef struct {
    uint32_t struct_size;
    uint32_t capacity;
    char *project;
    char *version;
    char *platform; /* empty string if build platform is unknown */
    char *protocol; /* link protocol version, not the application version */
    uint8_t elf_sha256[32];
} xiaotai_coprocessor_identity_t;

/* Serialize on a task. No ownership transfer, reset, open or close.
 * NULL arguments/buffers: INVALID_ARG. On failure leave outputs unchanged. */
typedef struct {
    /* Repeatable readiness check. Zero polls, UINT32_MAX waits forever.
     * TIMEOUT permits retry. The chip ID is for diagnostics only. */
    xiaotai_err_t (*wait_ready)(uint32_t timeout_ms, uint32_t *chip_id);
    /* Synchronous fresh read with a provider-bounded transaction deadline.
     * INVALID_STATE before readiness or on detected link loss (wait again).
     * NOT_FOUND for incomplete identity, TIMEOUT for deadline expiry,
     * FAIL for other transport failures. Never substitute a cached result. */
    xiaotai_err_t (*identify)(xiaotai_coprocessor_identity_t *out);
} xiaotai_coprocessor_ops_t;

#ifdef __cplusplus
}
#endif
