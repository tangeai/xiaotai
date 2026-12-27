// SPDX-License-Identifier: MIT
#undef NDEBUG
#include <assert.h>
#include "live_providers.h"
#include "live_surface.h"
#include "xiaotai/business_live.h"
#include "xiaotai/media_live.h"
#include "xiaotai/ui_live.h"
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

static int open_result;
static unsigned opens, installs, uninstalls, closes;

int xiaotai_live_surface_open(xiaotai_ui_surface_t *out)
{
    ++opens;
    out->ctx = &opens;
    return open_result;
}

void xiaotai_live_surface_close(void)
{
    assert(installs == closes + 1);
    if (result == XIAOTAI_OK) assert(uninstalls == 1);
    ++closes;
}

xiaotai_err_t xiaotai_live_business_video_generation(
    uint64_t revision, bool view, uint64_t generation, uint64_t *out)
{
    (void)revision; (void)view; (void)generation; (void)out;
    assert(0 && "assembly must not read business state");
    return XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_media_live_video_copy(
    uint64_t generation, const xiaotai_ui_surface_buffer_t *dst,
    uint8_t turns, bool cover, uint64_t *sequence, bool *visible)
{
    (void)generation; (void)dst; (void)turns; (void)cover; (void)sequence; (void)visible;
    assert(0 && "assembly must not render video");
    return XIAOTAI_ERR_INVALID_STATE;
}

xiaotai_err_t xiaotai_live_ui_surface_install(
    const xiaotai_ui_surface_t *surface, xiaotai_live_video_generation_fn generation,
    xiaotai_live_video_copy_fn copy)
{
    ++installs;
    assert(surface->ctx == &opens);
    assert(generation == xiaotai_live_business_video_generation);
    assert(copy == xiaotai_media_live_video_copy);
    return result;
}

void xiaotai_live_ui_surface_uninstall(void)
{
    ++uninstalls;
}

static void test_surface(void)
{
    live_surface_t surface = {0};
    assert(live_surface_start(NULL) == XIAOTAI_ERR_INVALID_ARG);
    live_surface_stop(NULL);
    open_result = -1;
    assert(live_surface_start(&surface) == XIAOTAI_ERR_NOT_SUPPORTED);
    live_surface_stop(&surface);
    assert(opens == 1 && !installs && !uninstalls && !closes);

    open_result = 0;
    result = XIAOTAI_ERR_INVALID_SIZE;
    assert(live_surface_start(&surface) == result);
    assert(closes == 1 && !uninstalls);
    live_surface_stop(&surface);
    assert(opens == 2 && installs == 1 && !uninstalls && closes == 1);

    result = XIAOTAI_OK;
    assert(!live_surface_start(&surface));
    assert(live_surface_start(&surface) == XIAOTAI_ERR_INVALID_STATE);
    assert(opens == 3 && installs == 2 && !uninstalls && closes == 1);
    live_surface_stop(&surface);
    live_surface_stop(&surface);
    assert(uninstalls == 1 && closes == 2);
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
    test_surface();
    return 0;
}
