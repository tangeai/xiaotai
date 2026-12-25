// SPDX-License-Identifier: MIT
/* Standalone C11 header check: companion_ui.h must compile cleanly with only
 * Layer-1 / framework / port headers (zero L2/L4/L5/L6/L7 private includes). */
#include "xiaotai/companion_ui.h"
#include "xiaotai/companion_ui.h"

int xiaotai_companion_ui_contract_anchor(void);
int xiaotai_companion_ui_contract_anchor(void)
{
    xiaotai_companion_ui_config_t cfg = {
        .display = 0U,
        .full_ui_capable = true,
        .has_touch = false,
        .declared_keys = 1U,
    };
    return xiaotai_companion_ui_should_use_status_panel(&cfg) ? 1 : 0;
}
