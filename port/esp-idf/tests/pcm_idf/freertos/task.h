// SPDX-License-Identifier: MIT
#pragma once
typedef int BaseType_t;
typedef unsigned UBaseType_t;
enum { pdPASS = 1, pdTRUE = 1, taskSCHEDULER_RUNNING = 2, portMAX_DELAY = -1 };
int xPortInIsrContext(void);
int xTaskGetSchedulerState(void);
unsigned uxTaskPriorityGet(void *task);
