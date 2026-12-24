// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <pthread.h>

typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;
typedef pthread_mutex_t portMUX_TYPE;

#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY UINT32_MAX
#define portMUX_INITIALIZER_UNLOCKED PTHREAD_MUTEX_INITIALIZER
#define portENTER_CRITICAL(m) (void)pthread_mutex_lock(m)
#define portEXIT_CRITICAL(m) (void)pthread_mutex_unlock(m)
#define portENTER_CRITICAL_ISR(m) (void)pthread_mutex_lock(m)
#define portEXIT_CRITICAL_ISR(m) (void)pthread_mutex_unlock(m)
#define portYIELD_FROM_ISR() ((void)0)
