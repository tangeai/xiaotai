// SPDX-License-Identifier: MIT
#pragma once
#include <time.h>

/* Private replacements used by clock_gate.c under its state lock. The
 * gate supplies non-null arguments and maps an empty zone to UTC0. */
int byle_zone_setenv(const char *key, const char *rule, int overwrite);
void byle_zone_apply(void);
struct tm *byle_zone_localtime_r(const time_t *instant, struct tm *out);
