// SPDX-License-Identifier: MIT
#pragma once
#include "mock_time.h"

typedef unsigned spinlock_t;
void spin_lock_init(spinlock_t *lock);
int is_cpu_int_nesting(void);
extern volatile unsigned char OSRunning;

enum { OS_NO_ERR = 0, OS_TIMEOUT = 11, OS_DEL_NO_PEND = 0 };
typedef struct {
    void *OSEventPtr;
    union {
        unsigned count;
        struct { unsigned OwnerNestingCtr; } OSMutex;
    };
    bool live;
} OS_EVENT;

int OSMutexCreate(OS_EVENT *m);
int OSMutexAccept(OS_EVENT *m);
int OSMutexPend(OS_EVENT *m, uint16_t ticks);
int OSMutexPost(OS_EVENT *m);
int OSMutexDel(OS_EVENT *m, int opt);
int OSSemCreate(OS_EVENT *s, uint16_t count);
int OSSemPend(OS_EVENT *s, uint16_t ticks);
int OSSemPost(OS_EVENT *s);
int OSSemDel(OS_EVENT *s, int opt);
