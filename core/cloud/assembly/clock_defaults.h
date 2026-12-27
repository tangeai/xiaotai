// SPDX-License-Identifier: MIT
#pragma once
/* Compatibility configuration for products without generated clock settings.
 * Platform builds can override each value independently. */
#ifndef XIAOTAI_LIVE_NTP_PRIMARY
#define XIAOTAI_LIVE_NTP_PRIMARY "ntp.aliyun.com"
#endif
#ifndef XIAOTAI_LIVE_NTP_SECONDARY
#define XIAOTAI_LIVE_NTP_SECONDARY "pool.ntp.org"
#endif
#ifndef XIAOTAI_LIVE_TIMEZONE
#define XIAOTAI_LIVE_TIMEZONE "CST-8"
#endif
