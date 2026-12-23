// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

typedef int BaseType_t;
#define pdFALSE 0
#define pdTRUE 1
#define pdMS_TO_TICKS(ms) ((ms) / 10u)
void vTaskDelay(unsigned ticks);
