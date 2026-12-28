// SPDX-License-Identifier: MIT
/* Standalone C11/C++17/C++20 check: companion_ui.h must compile cleanly with only
 * Layer-1 / framework / port headers (zero L2/L4/L5/L6/L7 private includes). */
#include "xiaotai/companion_ui.h"
#include "xiaotai/companion_ui.h"

int xiaotai_companion_ui_contract_anchor(void);
int xiaotai_companion_ui_contract_anchor(void)
{
    const xiaotai_companion_ui_config_t cfg = {0U, true, false, 1U, NULL, NULL};
    return xiaotai_companion_ui_should_use_status_panel(&cfg) ? 1 : 0;
}
