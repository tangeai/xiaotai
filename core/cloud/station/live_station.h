// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_provider.h"
#include "xiaotai/cloud_live.h"
static inline bool live_station_valid(const xiaotai_station_service_t *service)
{
    return service && service->profiles && service->row && service->submit && service->retry;
}

bool live_station_bound(void);
void live_station_start(const xiaotai_station_service_t *defaults);
void live_station_reset(void);
void live_station_install(xiaotai_live_system_hooks_t *hooks);
xiaotai_err_t live_station_subscribe(void);
