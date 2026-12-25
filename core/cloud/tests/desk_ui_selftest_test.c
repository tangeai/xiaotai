// SPDX-License-Identifier: MIT
/* xiaotai_desk_ui_api_selftest() without a configuration or a place for the
 * report: refused, and the caller's report stays as it was. The stages
 * themselves are read through the console in desk_console_status. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "xiaotai/desk_ui_contract.h"

int main(void)
{
    const xiaotai_desk_ui_api_config_t config = {0};
    xiaotai_desk_ui_api_report_t report, before;
    memset(&report, 0x5a, sizeof report);
    memcpy(&before, &report, sizeof before);
    assert(xiaotai_desk_ui_api_selftest(NULL, &report) == XIAOTAI_ERR_INVALID_ARG);
    assert(!memcmp(&before, &report, sizeof before));
    assert(xiaotai_desk_ui_api_selftest(&config, NULL) == XIAOTAI_ERR_INVALID_ARG);
    assert(xiaotai_desk_ui_api_selftest(NULL, NULL) == XIAOTAI_ERR_INVALID_ARG);
    puts("cloud_desk_ui: ok");
    return 0;
}
