// SPDX-License-Identifier: MIT
#pragma once
/* The shared storage worker reports asynchronous errors through log_gate.
 * Only evaluate the arguments while the module's log level permits it. */
#include "xiaotai/port/os.h"
#include <stdio.h>

#define XIAOTAI_LOG_PORT(level, letter, tag, format, ...)                          \
    do {                                                                           \
        if (xiaotai_log_enabled((level), (tag)))                                   \
            printf(letter " (%u) %s: " format "\n",                               \
                   (unsigned)(xiaotai_time_us() / 1000), (tag), ##__VA_ARGS__);    \
    } while (0)
