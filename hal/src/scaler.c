// SPDX-License-Identifier: MIT
#include "xiaotai/scaler.h"
#if defined(XIAOTAI_HAL_SCALER) && XIAOTAI_HAL_SCALER
#include "xiaotai/port/scaler.h"
#include <errno.h>

int xt_hal_scaler_open(xt_scaler_t **out)
{
    return out ? xt_port_scaler_open(out) : -EINVAL;
}

int xt_hal_scaler_fit(xt_scaler_t *ctx, const uint32_t *src, size_t len,
                      unsigned char *dst, size_t capacity)
{
    if (!ctx || !src || !dst || !len || !capacity) return -EINVAL;
    return xt_port_scaler_fit(ctx, src, len, dst, capacity);
}

void xt_hal_scaler_close(xt_scaler_t *ctx)
{
    if (ctx) xt_port_scaler_close(ctx);
}
#endif /* XIAOTAI_HAL_SCALER */
