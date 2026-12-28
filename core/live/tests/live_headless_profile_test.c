// SPDX-License-Identifier: MIT
#include "xiaotai/ui_contract.h"
#include <assert.h>

int main(void)
{
    const xiaotai_ui_request_t request = {
        .version = XIAOTAI_UI_CONTRACT_VERSION,
        .size = sizeof request,
        .action = XIAOTAI_UI_WIFI_PROFILE,
        .value = XIAOTAI_UI_WIFI_JOIN,
    };
    const xiaotai_ui_wifi_profile_t profile = {0};
    /* Headless entry points reject credentials before taking the live lock. */
    assert(xiaotai_ui_post_wifi_local(NULL, &profile) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_post_wifi_local(&request, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_ui_post_wifi_local(&request, &profile) == XIAOTAI_ERR_NOT_SUPPORTED);
    return 0;
}
