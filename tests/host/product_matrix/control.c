// SPDX-License-Identifier: MIT
#include "xiaotai_product_config.h"
#define main standalone_control_main
#include "remote_control_test.c"
#undef main

_Static_assert(XIAOTAI_FEATURE_REMOTE_CONTROL == 1, "control must survive camera pruning");
_Static_assert(XIAOTAI_FEATURE_LIVE_VIEW == 0 && XIAOTAI_FEATURE_VIDEO_CALL == 0, "no video");

int main(void)
{
    /* Generated products have ranked leases. The unranked fallback is
     * exclusive to standalone clients without a product manifest. */
    exercise(true);
    return 0;
}
