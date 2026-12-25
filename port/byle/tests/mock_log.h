// SPDX-License-Identifier: MIT
#pragma once
#include <assert.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>

#ifndef __LOG_LEVEL
#define __LOG_LEVEL 0
#endif
#define __LOG_DEBUG 1
#define __LOG_INFO 2
#define __LOG_WARN 3
#define __LOG_ERROR 4
#define __LOG_CHAR 5
#define OS_CPU_ID 0
#define DEFINE_SPINLOCK(name) pthread_mutex_t name = PTHREAD_MUTEX_INITIALIZER

extern _Thread_local int OSRunning, mock_isr, mock_masked, irq_lock_cnt[2], cpu_lock_cnt[2];
extern int mock_threshold;

static inline int is_cpu_int_nesting(void) { return mock_isr; }
static inline int cpu_irq_disabled(void) { return mock_masked; }
static inline void spin_lock(pthread_mutex_t *m) { assert(!pthread_mutex_lock(m)); }
static inline void spin_unlock(pthread_mutex_t *m) { assert(!pthread_mutex_unlock(m)); }
static inline void log_level(int level) { mock_threshold = (signed char)level; }

/* Intercept at the SDK header, before libc can fortify a call to vsnprintf. */
extern _Thread_local int mock_format_failure;
static inline int mock_log_format(char *s, size_t size, const char *fmt, va_list args)
{
    return mock_format_failure ? -1 : vsnprintf(s, size, fmt, args);
}
#define vsnprintf mock_log_format
