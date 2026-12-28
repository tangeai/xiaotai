// SPDX-License-Identifier: MIT
#pragma once
#include <assert.h>
typedef int portMUX_TYPE;
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(m) do { assert(!*(m)); ++*(m); } while (0)
#define portEXIT_CRITICAL(m) do { assert(*(m) == 1); --*(m); } while (0)
#define portENTER_CRITICAL_ISR portENTER_CRITICAL
#define portEXIT_CRITICAL_ISR portEXIT_CRITICAL
