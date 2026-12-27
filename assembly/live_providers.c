// SPDX-License-Identifier: MIT
#include "live_providers.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/net_live.h"

xiaotai_err_t live_providers_resolve(xiaotai_live_providers_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    xiaotai_live_providers_t providers = {
        .version = XIAOTAI_LIVE_ASSEMBLY_VERSION,
        .size = sizeof(providers),
        .prepare = xiaotai_hal_live_prepare,
        .snapshot = xiaotai_net_live_snapshot,
    };
    xiaotai_err_t err = xiaotai_net_live_pump_get(&providers.pump);
    if (err == XIAOTAI_OK) *out = providers;
    return err;
}
