// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* Call once during platform startup after SDK timers are available. */
bool byle_time_init(void);

typedef enum {
    BYLE_POLL,
    BYLE_FOREVER,
    BYLE_TIMED,
    BYLE_EXPIRED,
} byle_wait_kind_t;

typedef struct {
    byle_wait_kind_t kind;
    uint16_t ticks; /* Only BYLE_TIMED supplies a positive SDK timeout. */
} byle_wait_t;

/* Create one deadline per operation. Recheck it after each timed wait,
 * including intermediate locks. Never pass a poll to a blocking SDK API. */
int64_t byle_wait_deadline(uint32_t timeout_ms);
byle_wait_t byle_wait_next(int64_t deadline_us);
