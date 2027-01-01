// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef int BaseType_t;
typedef uint32_t TickType_t;
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY UINT32_MAX
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
BaseType_t xPortGetCoreID(void);
BaseType_t xPortInIsrContext(void);
TickType_t xTaskGetTickCount(void);
TickType_t xTaskGetTickCountFromISR(void);
#define pdTICKS_TO_MS(ticks) ((uint32_t)(ticks))
