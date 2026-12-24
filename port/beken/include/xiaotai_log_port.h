// SPDX-License-Identifier: MIT
#pragma once
/* xiaotai/port/log.h on Beken BK7258 (Armino SMP). Lines pass XiaoTai's own
 * gate (xiaotai_log_enabled) and are emitted through the Armino raw log sink
 * without leaking vendor types into port/include/. */
#include <inttypes.h>
#include <components/log.h>

extern uint32_t xiaotai_bk_log_timestamp_ms(void);

#define XIAOTAI_LOG_PORT(level, letter, tag, format, ...)                                          \
    do {                                                                                           \
        if (xiaotai_log_enabled((level), (tag)))                                                   \
            BK_LOG_RAW(letter " (%" PRIu32 ") %s: " format "\n",                                   \
                       xiaotai_bk_log_timestamp_ms(), (tag), ##__VA_ARGS__);                       \
    } while (0)
