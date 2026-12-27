// SPDX-License-Identifier: MIT
#include "live_surface.h"
#include "xiaotai/business_live.h"
#include "xiaotai/hal_live.h"
#include "xiaotai/media_live.h"
#include "xiaotai/ui_live.h"

xiaotai_err_t live_surface_start(live_surface_t *binding)
{
    if (!binding) return XIAOTAI_ERR_INVALID_ARG;
    if (binding->installed) return XIAOTAI_ERR_INVALID_STATE;

    xiaotai_ui_surface_t surface = {0};
    if (xiaotai_live_surface_open(&surface)) return XIAOTAI_ERR_NOT_SUPPORTED;
    const xiaotai_err_t err = xiaotai_live_ui_surface_install(
        &surface, xiaotai_live_business_video_generation, xiaotai_media_live_video_copy);
    if (err != XIAOTAI_OK) {
        xiaotai_live_surface_close();
        return err;
    }
    binding->installed = true;
    return XIAOTAI_OK;
}

void live_surface_stop(live_surface_t *binding)
{
    if (!binding || !binding->installed) return;
    xiaotai_live_ui_surface_uninstall();
    xiaotai_live_surface_close();
    binding->installed = false;
}
