/* Source-level adapter for the public HM application. No Lierda firmware ABI. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
typedef uint8_t UINT8;
typedef uint16_t UINT16;
typedef uint32_t UINT32;
typedef int32_t INT32;
typedef uint8_t uint8;
typedef uint16_t uint16;
typedef uint32_t uint32;
typedef int32_t int32;
typedef int LiotOSStatus_t;
typedef void *liot_task_t,*liot_sem_t,*liot_mutex_t,*liot_queue_t;
#define LIOT_APP_TASK_PRIORITY 8
#define LIOT_WAIT_FOREVER UINT32_MAX
#define LIOT_NO_WAIT 0u
#define LIOT_OSI_SUCCESS 0
#define LIOT_OSI_SEMA_IS_FULL -2
#define liot_rtos_free free
#define liot_rtos_malloc malloc
void vPortEnterCritical(void);
void vPortExitCritical(void);
#define liot_rtos_enter_critical vPortEnterCritical
#define liot_rtos_exit_critical vPortExitCritical
uint32_t liot_rtos_get_running_time(void);
void liot_rtos_task_sleep_ms(uint32_t ms);
void liot_rtos_task_sleep_s(uint32_t sec);
int liot_rtos_task_create(liot_task_t *,uint32_t,uint8_t,const char *,void (*)(void *),void *,...);
int liot_rtos_task_change_priority(liot_task_t,uint8_t,uint8_t *);
int liot_rtos_task_get_current_ref(liot_task_t *);
int liot_rtos_task_delete(liot_task_t);
int liot_rtos_semaphore_create(liot_sem_t *,uint32_t);
int liot_rtos_semaphore_wait(liot_sem_t,uint32_t);
int liot_rtos_semaphore_release(liot_sem_t);
int liot_rtos_semaphore_get_cnt(liot_sem_t,uint32_t *);
int liot_rtos_semaphore_delete(liot_sem_t);
int liot_rtos_mutex_create(liot_mutex_t *);
int liot_rtos_mutex_lock(liot_mutex_t,uint32_t);
int liot_rtos_mutex_unlock(liot_mutex_t);
int liot_rtos_mutex_delete(liot_mutex_t);
int liot_rtos_queue_create(liot_queue_t *,uint32_t,uint32_t);
int liot_rtos_queue_release(liot_queue_t,uint32_t,const void *,uint32_t);
int liot_rtos_queue_wait(liot_queue_t,void *,uint32_t,uint32_t);
int liot_rtos_queue_delete(liot_queue_t);
uint32_t liot_xPortGetFreeHeapSize(void);
uint32_t liot_xPortGetMaximumFreeBlockSize(void);
uint32_t liot_xPortGetTotalHeapSize(void);
uint32_t liot_xPortGetMinimumEverFreeHeapSize(void);
uint32_t liot_true_rand(void);
#define liot_rtos_rand liot_true_rand
