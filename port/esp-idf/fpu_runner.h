// SPDX-License-Identifier: MIT
#pragma once
#ifdef ESP_PLATFORM
#include "sdkconfig.h"
#endif

/* IDF lazily pins an unbound S3 task on its first FPU instruction. */
#if defined(CONFIG_IDF_TARGET_ESP32S3) && !defined(CONFIG_FREERTOS_UNICORE)
#define XT_S3_FPU_ISOLATE 1

/* Synchronous, task context only. The callback may borrow the caller's
 * arguments until it returns. Never acquire an owner lock or dispatch again. */
int xt_fpu_run(int (*callback)(void *), void *arg);
#else
#define XT_S3_FPU_ISOLATE 0
#endif
