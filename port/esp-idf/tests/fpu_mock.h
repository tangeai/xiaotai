// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>

enum fpu_mode { EARLY, WAIT_FIRST, RACE, NO_JOB, NO_SEM, NO_TASK, ISR, SUSPENDED };
extern enum fpu_mode fpu_mode;
extern _Thread_local bool on_worker;
extern unsigned tasks;
void finish_worker(void);
#ifdef TEST_FPU_RUNNER
#define EXPECT_WORKER() assert(on_worker)
#else
#define EXPECT_WORKER() ((void)0)
#endif
