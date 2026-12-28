// SPDX-License-Identifier: MIT
#include "cache_internal.h"

/* Host devices share coherent memory. Model line ownership for driver tests. */
enum { HOST_LINE = 64 };

static xiaotai_err_t clean(const void *data, uint32_t bytes)
{
    return cache_validate(data, bytes, HOST_LINE, false);
}

static xiaotai_err_t invalidate(void *data, uint32_t bytes)
{
    return cache_validate(data, bytes, HOST_LINE, true);
}

const xiaotai_chip_cap_t *bus_cache_query(void)
{
    static const xiaotai_cache_ops_t ops = {clean, invalidate};
    static const xiaotai_chip_cap_t cap = CACHE_CAP(HOST_LINE, ops);
    return &cap;
}
