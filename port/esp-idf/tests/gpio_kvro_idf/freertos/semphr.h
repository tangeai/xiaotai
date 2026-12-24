// SPDX-License-Identifier: MIT
#pragma once
#include "freertos/FreeRTOS.h"
#include "xiaotai/port/os.h"

typedef struct {
    xiaotai_mutex_t mutex;
    bool ready;
} StaticSemaphore_t;
typedef StaticSemaphore_t *SemaphoreHandle_t;

static inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t *buf)
{
    if (!buf || xiaotai_mutex_init(&buf->mutex) != XIAOTAI_OK) return NULL;
    buf->ready = true;
    return buf;
}
static inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t wait)
{
    if (!s || !s->ready) return pdFALSE;
    return xiaotai_mutex_lock(&s->mutex, wait == portMAX_DELAY ? XIAOTAI_WAIT_FOREVER : wait) ? pdTRUE : pdFALSE;
}
static inline BaseType_t xSemaphoreGive(SemaphoreHandle_t s)
{
    if (!s || !s->ready) return pdFALSE;
    xiaotai_mutex_unlock(&s->mutex);
    return pdTRUE;
}
