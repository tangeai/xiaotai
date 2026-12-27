// SPDX-License-Identifier: MIT
#pragma once
enum { LIOT_SLEEP_MODE_NORMAL = 1 };
typedef struct { int mode; } LiotSleepModeCfg_t;
void Liot_SleepSetMode(LiotSleepModeCfg_t *);
