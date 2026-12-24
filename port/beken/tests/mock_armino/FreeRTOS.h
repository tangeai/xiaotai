// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef uint32_t TickType_t;
typedef uint32_t UBaseType_t;
typedef int32_t BaseType_t;
typedef uint32_t StackType_t;
typedef uint32_t EventBits_t;
typedef void *TaskHandle_t;
typedef void *QueueHandle_t;
typedef void *EventGroupHandle_t;

#define pdFALSE ((BaseType_t)0)
#define pdTRUE ((BaseType_t)1)
#define portMAX_DELAY ((TickType_t)0xFFFFFFFFU)
#ifndef configTICK_RATE_HZ
#define configTICK_RATE_HZ 1000U
#endif
#define configMAX_PRIORITIES 10U
#define INCLUDE_uxTaskGetStackHighWaterMark 1
