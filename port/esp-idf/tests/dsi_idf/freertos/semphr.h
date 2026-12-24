// SPDX-License-Identifier: MIT
#pragma once
#include "freertos/FreeRTOS.h"

typedef struct {
    int count;
} StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;

static inline SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *buf)
{
    buf->count = 0;
    return buf;
}
static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    (void)wait;
    if (!s || s->count <= 0) return pdFALSE;
    s->count = 0;
    return pdTRUE;
}
static inline BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t s, BaseType_t *woken)
{
    if (woken) *woken = pdFALSE;
    if (!s) return pdFALSE;
    s->count = 1;
    return pdTRUE;
}
static inline void vSemaphoreDelete(SemaphoreHandle_t s) { (void)s; }
