// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

/* The production translation unit sees the same 100 Hz, two-core SDK surface. */
#define OS_TICKS_PER_SEC 100
#define OS_CPU_ID 1
#define DEFINE_SPINLOCK(name) unsigned name = 0
extern volatile uint32_t mock_jiffies;
extern volatile uint32_t mock_period;
#define jiffies mock_jiffies
#define TICK_CNT mock_count()
#define TICK_PRD mock_period
uint32_t mock_count(void);
void spin_lock(unsigned *lock);
void spin_unlock(unsigned *lock);
extern void *OSTCBCur[2];
void uCOS_ENTER_CRITICAL(void);
void uCOS_EXIT_CRITICAL(void);
void OS_SchedRoundRobin(void *task);
int OS_Sched(void);
void os_time_dly(int ticks);
uint16_t usr_timer_add(void *priv, void (*callback)(void *), uint32_t ms, uint8_t priority);
