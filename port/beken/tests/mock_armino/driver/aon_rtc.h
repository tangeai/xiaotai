// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stdint.h>
#include <sys/time.h>

struct timezone;

uint64_t bk_aon_rtc_get_us(void);
bk_err_t bk_rtc_gettimeofday(struct timeval *tv, void *ptz);
bk_err_t bk_rtc_settimeofday(const struct timeval *tv, const struct timezone *tz);
