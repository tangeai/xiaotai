// SPDX-License-Identifier: MIT
/* Compile as a composition root, before the compatibility declarations. */
#include "xiaotai/ui_live.h"
#include "xiaotai/ui_live.h"
#include "xiaotai/console_live.h"
#include "xiaotai/business_live.h"
#include "xiaotai/net_live.h"
#include "xiaotai/net_api_live.h"
#include "xiaotai/media_live.h"
#include "xiaotai/hal_live.h"

/* The factory returns options and their cleanup as one value. */
void check_ui_provider(xiaotai_live_ui_provider_fn provide)
{
    xiaotai_err_t (*factory)(xiaotai_live_ui_provider_t *) = provide;
    (void)factory;
}

void check_live_providers(void)
{
    xiaotai_live_providers_t providers = {
        XIAOTAI_LIVE_ASSEMBLY_VERSION, sizeof(xiaotai_live_providers_t),
        xiaotai_hal_live_prepare, xiaotai_net_live_snapshot, {NULL, NULL}
    };
    const xiaotai_station_service_t station = {
        xiaotai_net_live_profiles, xiaotai_net_live_profile_row,
        xiaotai_net_live_profile_submit, xiaotai_net_live_retry
    };
    const xiaotai_live_ui_provider_t ui = {
        {XIAOTAI_LIVE_OPTIONS_VERSION, sizeof(xiaotai_live_options_t), xiaotai_live_ui_app, NULL, 0},
        xiaotai_live_ui_surface_uninstall
    };
    (void)station;
    (void)ui;
    xiaotai_live_display_t display;
    xiaotai_application_t app;
    xiaotai_module_t module;
    xiaotai_live_video_source_t source;
    xiaotai_ui_surface_t surface;
    bool saved;
    uint32_t needs;
    xiaotai_live_boot_network_t boot = xiaotai_net_live_boot_network();

    providers.prepare(&needs, &display);
    xiaotai_net_live_module(NULL, &module);
    xiaotai_net_live_boot_wifi_saved(&saved);
    xiaotai_net_live_profiles(NULL, NULL);
    xiaotai_net_live_profile_row(1, 0, NULL);
    xiaotai_net_live_profile_submit(0, 0, NULL);
    xiaotai_net_live_retry();
    xiaotai_net_live_pump_get(&providers.pump);
    xiaotai_live_business_install(providers.snapshot, &providers.pump);
    xiaotai_live_ui_install(&display);
    xiaotai_live_ui_app(&app);
    xiaotai_live_console_app(&app);
    xiaotai_media_live_video_source_get(&source);
    xiaotai_live_video_ui_install(&source);
    xiaotai_live_video_ui_install(NULL);
    xiaotai_live_surface_open(&surface);
    xiaotai_live_ui_surface_install(&surface, xiaotai_live_business_video_generation,
                                    xiaotai_media_live_video_copy);
    xiaotai_live_ui_surface_uninstall();
    xiaotai_live_surface_close();
    (void)boot;
}

/* Reject signature, linkage or type drift while the legacy header exists. */
#include "xiaotai/live_assembly.h"
