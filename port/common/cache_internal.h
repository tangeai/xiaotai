// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/chip.h"
#include "xiaotai/port/mem.h"

const xiaotai_chip_cap_t *bus_cache_query(void);

#define CACHE_CAP(bytes, table) {sizeof(xiaotai_chip_cap_t), XIAOTAI_CHIP_CACHE, \
    XIAOTAI_CACHE_API_VERSION_MAJOR, XIAOTAI_CACHE_API_VERSION_MINOR, XIAOTAI_CACHE_API_VERSION_PATCH, \
    XIAOTAI_CACHE_BULK | XIAOTAI_CACHE_PARTIAL_CLEAN, bytes, sizeof(table), &(table)}

static inline xiaotai_err_t cache_validate(const void *data, uint32_t bytes, uint32_t alignment,
                                         bool invalidate)
{
    const uintptr_t start = (uintptr_t)data;
    if (!data || (invalidate && start % alignment)) return XIAOTAI_ERR_INVALID_ARG;
    if (!bytes || bytes > UINTPTR_MAX - start || (invalidate && bytes % alignment))
        return XIAOTAI_ERR_INVALID_SIZE;
    return XIAOTAI_OK;
}
