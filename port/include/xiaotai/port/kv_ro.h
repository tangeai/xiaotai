// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_KV_RO_API_VERSION_MAJOR 1U
#define XIAOTAI_KV_RO_API_VERSION_MINOR 0U
#define XIAOTAI_KV_RO_API_VERSION_PATCH 0U

/* Optional XIAOTAI_CHIP_KV_RO. features = 0, limit = maximum string bytes
 * including NUL. Task context, synchronous, all buffers borrowed until return.
 * Read only the named partition, never create, erase or fall back to default KV.
 * Empty names, NULL arguments or zero capacity: INVALID_ARG. Missing partition,
 * namespace or key: NOT_FOUND. Value exceeds capacity or limit: INVALID_SIZE.
 * On failure leave out unchanged. Never log values or retain temporary copies. */
typedef struct {
    xiaotai_err_t (*get_str)(const char *partition, const char *space, const char *key,
                             char *out, size_t capacity, uint32_t timeout_ms);
} xiaotai_kv_ro_ops_t;

#ifdef __cplusplus
}
#endif
