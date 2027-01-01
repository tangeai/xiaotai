// SPDX-License-Identifier: MIT
#pragma once
#include "freertos/FreeRTOS.h"
#include "xiaotai/port/os.h"

typedef struct {
    xiaotai_signal_t sig;
    bool initialized;
} StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;

static inline SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *buf)
{
    if (!buf) return NULL;
    if (xiaotai_signal_init(&buf->sig) != XIAOTAI_OK) return NULL;
    buf->initialized = true;
    return buf;
}
static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    if (!s || !s->initialized) return pdFALSE;
    uint32_t ms = (wait == portMAX_DELAY) ? XIAOTAI_WAIT_FOREVER : (uint32_t)wait;
    return xiaotai_signal_take(&s->sig, ms) ? pdTRUE : pdFALSE;
}
static inline BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    if (!s || !s->initialized) return pdFALSE;
    xiaotai_signal_give(&s->sig);
    return pdTRUE;
}

static inline BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t s, BaseType_t *woken)
{
    if (woken) *woken = pdFALSE;
    if (!s || !s->initialized) return pdFALSE;
    xiaotai_signal_give_from_isr(&s->sig);
    return pdTRUE;
}
static inline void vSemaphoreDelete(SemaphoreHandle_t s)
{
    if (!s || !s->initialized) return;
    xiaotai_signal_deinit(&s->sig);
    s->initialized = false;
}
