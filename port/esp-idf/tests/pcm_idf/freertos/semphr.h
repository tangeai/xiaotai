// SPDX-License-Identifier: MIT
#pragma once
#include <stdatomic.h>
#include <stdbool.h>
typedef struct { atomic_bool ready; } StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;
SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *storage);
int xSemaphoreGive(SemaphoreHandle_t sem);
int xSemaphoreTake(SemaphoreHandle_t sem, int ticks);
void vSemaphoreDelete(SemaphoreHandle_t sem);
