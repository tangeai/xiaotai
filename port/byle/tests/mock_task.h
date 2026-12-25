// SPDX-License-Identifier: MIT
#pragma once
#include "mock_time.h"
#include <stddef.h>

typedef uint32_t OS_STK;
typedef struct {
    uint8_t OSTCBPrio, OSCoreAffinity, fork_thread;
    OS_STK stk_size, *p_stk_base;
    char *name;
} OS_TCB;

#define OS_TASK_SELF ((char *)1)
#define OS_NO_ERR 0
#define OS_MAX_TASKS 31
extern volatile unsigned char OSRunning;
int is_cpu_int_nesting(void);
unsigned char OSTaskCreate(void (*fn)(void *), OS_TCB *tcb, void *arg, OS_STK *top,
                           unsigned char priority, void **queue, uint16_t size,
                           unsigned char slice, char *name);
unsigned char OSTaskChangePrio(char *name, unsigned char priority);
void *os_task_get_handle(const char *name);
int os_task_del(const char *name);
int os_task_del_res(const char *name);
