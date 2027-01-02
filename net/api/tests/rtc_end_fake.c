// SPDX-License-Identifier: MIT
/* Backends without a peer-close send error never confirm one. */
#include "xiaotai/rtc_backend.h"

xiaotai_rtc_end_t xiaotai_rtc_tirtc_end(int detail)
{
    (void)detail;
    return XIAOTAI_RTC_END_FAILED;
}
