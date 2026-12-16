// SPDX-License-Identifier: MIT
#include <assert.h>
#include <stdio.h>
#include "xiaotai/net_rtc.h"

int main(void)
{
    assert(xiaotai_net_rtc_package(NULL) == XIAOTAI_ERR_INVALID_ARG);
    xiaotai_net_rtc_package_t package = {.id = "stale", .version = "0", .sha256 = "x"};
    assert(xiaotai_net_rtc_package(&package) == XIAOTAI_ERR_NOT_SUPPORTED);
    assert(package.id == NULL && package.version == NULL && package.sha256 == NULL);
    puts("net_rtc_stub: ok");
    return 0;
}
