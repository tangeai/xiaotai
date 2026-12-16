// SPDX-License-Identifier: MIT
/* Builds without a TiRTC package: nothing is linked, nothing is pretended. */
#include <stddef.h>
#include "xiaotai/net_rtc.h"

xiaotai_err_t xiaotai_net_rtc_package(xiaotai_net_rtc_package_t *out)
{
    if (out == NULL) return XIAOTAI_ERR_INVALID_ARG;
    *out = (xiaotai_net_rtc_package_t){0};
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
