// SPDX-License-Identifier: MIT
#pragma once

#include "xiaotai/port/chip.h"

#ifdef __cplusplus
extern "C" {
#endif

#define XIAOTAI_SLEEP_API_VERSION_MAJOR 1U
#define XIAOTAI_SLEEP_API_VERSION_MINOR 0U
#define XIAOTAI_SLEEP_API_VERSION_PATCH 0U

/* Reserved only. No entry point for entering sleep. */
#define XIAOTAI_SLEEP_TIMER 1U
#define XIAOTAI_SLEEP_PIN 2U

typedef struct {
    xiaotai_err_t (*query)(uint32_t *sources);
    xiaotai_err_t (*configure)(uint32_t sources, uint32_t pin, uint32_t delay_ms);
} xiaotai_sleep_ops_t;

#ifdef __cplusplus
}
#endif
