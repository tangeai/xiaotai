// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include "live_providers.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/net_live.h"

static xiaotai_err_t result;
static unsigned requests;

xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *needs, xiaotai_live_display_t *display)
{
    (void)needs;
    (void)display;
    assert(0 && "resolving providers must not initialize the board");
    return XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_net_live_snapshot(xiaotai_live_network_t *network)
{
    (void)network;
    assert(0 && "resolving providers must not read network state");
    return XIAOTAI_ERR_INVALID_STATE;
}

static xiaotai_err_t stop(uint64_t generation)
{
    (void)generation;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_net_live_pump_get(xiaotai_live_pump_t *out)
{
    ++requests;
    out->stop = stop;
    return result;
}

int main(void)
{
    xiaotai_live_providers_t providers = {.version = 42, .size = 73};
    assert(live_providers_resolve(NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(requests == 0);
    result = XIAOTAI_ERR_BUSY;
    assert(live_providers_resolve(&providers) == result);
    assert(providers.version == 42 && providers.size == 73);
    assert(!providers.prepare && !providers.snapshot && !providers.pump.stop);
    result = XIAOTAI_OK;
    assert(live_providers_resolve(&providers) == XIAOTAI_OK);
    assert(requests == 2);
    assert(providers.version == XIAOTAI_LIVE_ASSEMBLY_VERSION);
    assert(providers.size == sizeof(providers));
    assert(providers.prepare == xiaotai_hal_live_prepare);
    assert(providers.snapshot == xiaotai_net_live_snapshot);
    assert(providers.pump.stop == stop);
    return 0;
}
