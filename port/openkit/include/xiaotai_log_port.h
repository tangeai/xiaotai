// SPDX-License-Identifier: MIT
#pragma once

#include "liot_log.h"

#define XIAOTAI_LOG_PORT(level, letter, tag, format, ...)                     \
    do {                                                                      \
        if (xiaotai_log_enabled((level), (tag)))                              \
            liot_trace(letter " (%s) " format "\r\n", (tag), ##__VA_ARGS__); \
    } while (0)
