// SPDX-License-Identifier: MIT
#pragma once
/* Host double for the subset of OpenKit used by the port. */
#include <stdint.h>
#include <stdlib.h>
#include <pthread.h>

#define LIOT_OSI_SUCCESS 0
#define LIOT_WAIT_FOREVER UINT32_MAX
#define APP_PRIORITY_LOW 4
#define APP_PRIORITY_REALTIME 28
#define liot_rtos_calloc calloc
#define liot_rtos_free free
#define liot_rtos_task_yield sched_yield
typedef struct task *liot_task_t;
typedef struct channel *liot_sem_t;
typedef struct channel *liot_queue_t;
typedef pthread_mutex_t *liot_mutex_t;

int liot_rtos_task_create(liot_task_t *, uint32_t, uint8_t, char *, void (*)(void *), void *);
int liot_rtos_task_get_current_ref(liot_task_t *);
int liot_rtos_task_change_priority(liot_task_t, uint8_t, uint8_t *);
int liot_rtos_task_delete(liot_task_t);
void liot_rtos_task_sleep_ms(uint32_t);
uint32_t liot_rtos_task_get_stack_space(liot_task_t);
uint32_t liot_rtos_get_running_time(void);
void liot_rtos_enter_critical(void);
void liot_rtos_exit_critical(void);
uint32_t liot_rtos_enter_critical_from_isr(void);
void liot_rtos_exit_critical_from_isr(uint32_t);

int liot_rtos_mutex_create(liot_mutex_t *);
int liot_rtos_mutex_delete(liot_mutex_t);
int liot_rtos_mutex_lock(liot_mutex_t, uint32_t);
int liot_rtos_mutex_unlock(liot_mutex_t);
int liot_rtos_semaphore_create_ex(liot_sem_t *, uint32_t, uint32_t);
int liot_rtos_semaphore_wait(liot_sem_t, uint32_t);
int liot_rtos_semaphore_release(liot_sem_t);
int liot_rtos_semaphore_delete(liot_sem_t);
int liot_rtos_queue_create(liot_queue_t *, uint32_t, uint32_t);
int liot_rtos_queue_wait(liot_queue_t, void *, uint32_t, uint32_t);
int liot_rtos_queue_release(liot_queue_t, uint32_t, uint8_t *, uint32_t);
int liot_rtos_queue_get_cnt(liot_queue_t, uint32_t *);
int liot_rtos_queue_delete(liot_queue_t);
int liot_rtos_queue_reset(liot_queue_t);
uint32_t liot_rtos_get_system_tick(void);
