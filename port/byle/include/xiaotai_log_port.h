// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/port/os.h"

/* Private BR28 glue. Check the caller before log_gate's compiler-rt atomics. */
bool byle_log_ready(void);
uint32_t byle_log_dropped(void);
void byle_log_write(const char *format, ...) __attribute__((format(printf, 1, 2)));

#define XIAOTAI_LOG_PORT(level, letter, tag, format, ...)                                    \
    do {                                                                                     \
        if (byle_log_ready()) {                                                              \
            const char *const byle_log_tag_ = (tag);                                         \
            if (xiaotai_log_enabled((level), byle_log_tag_))                                 \
                byle_log_write(letter " (%llu) %s: " format,                                 \
                               (unsigned long long)xiaotai_time_us() / 1000ULL,               \
                               byle_log_tag_, ##__VA_ARGS__);                                \
        }                                                                                    \
    } while (0)
