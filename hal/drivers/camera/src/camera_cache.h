// SPDX-License-Identifier: MIT
#pragma once
#include "camera_query.h"
#include "xiaotai/port/mem.h"

static inline xiaotai_err_t camera_cache(uint32_t required, const xiaotai_chip_cap_t **out)
{
    if (!xiaotai_camera_query || !xiaotai_mem_has_external()) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *api = xiaotai_camera_query(XIAOTAI_CHIP_DISCOVERY);
    if (!api) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (api->struct_size < sizeof(*api)) return XIAOTAI_ERR_INVALID_SIZE;
    if (api->id != XIAOTAI_CHIP_DISCOVERY || api->major != 1 || api->minor < 7)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_chip_cap_t *cap = xiaotai_camera_query(XIAOTAI_CHIP_CACHE);
    if (!cap) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->struct_size < sizeof(*cap)) return XIAOTAI_ERR_INVALID_SIZE;
    required |= XIAOTAI_CACHE_BULK;
    if (cap->id != XIAOTAI_CHIP_CACHE || cap->major != XIAOTAI_CACHE_API_VERSION_MAJOR ||
        (cap->features & required) != required || !cap->limit || (cap->limit & (cap->limit - 1U)) ||
        !cap->ops) return XIAOTAI_ERR_NOT_SUPPORTED;
    if (cap->ops_size < sizeof(xiaotai_cache_ops_t)) return XIAOTAI_ERR_INVALID_SIZE;
    const xiaotai_cache_ops_t *ops = cap->ops;
    if (!ops->clean || !ops->invalidate) return XIAOTAI_ERR_NOT_SUPPORTED;
    *out = cap;
    return XIAOTAI_OK;
}
