// SPDX-License-Identifier: MIT
#pragma once
#include <stdio.h>
#define XIAOTAI_LOG_PORT(level, letter, tag, format, ...) \
    do { \
        if (xiaotai_log_enabled((level), (tag))) \
            fprintf(stderr, letter " (%s) " format "\n", (tag), ##__VA_ARGS__); \
    } while (0)
