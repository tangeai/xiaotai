// SPDX-License-Identifier: MIT
#include "xiaotai/business_live.h"
#include "xiaotai/net_api_live.h"

/* These identifiers must remain undeclared, including via transitive includes. */
enum {
    xiaotai_net_live_snapshot,
    xiaotai_net_live_module,
    xiaotai_net_live_boot_network,
    xiaotai_net_live_boot_wifi_saved,
    xiaotai_net_live_profiles,
    xiaotai_net_live_profile_row,
    xiaotai_net_live_profile_submit,
    xiaotai_net_live_retry
};

void check_business_injection(xiaotai_live_snapshot_fn snapshot)
{
    xiaotai_live_pump_t pump;
    xiaotai_net_live_pump_get(&pump);
    xiaotai_live_business_install(snapshot, &pump);
}
