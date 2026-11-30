#ifndef XIAOTAI_BYLE_OSAL_H
#define XIAOTAI_BYLE_OSAL_H

/* Beken rtos_* names implemented on top of uC/OS-II.
 *
 * Signatures match the Beken SDK so the copied platform runtime compiles
 * unchanged. Stack sizes are bytes here; byle_osal converts to uC/OS words. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "os/os_api.h"

typedef OS_MUTEX *beken_mutex_t;
typedef OS_SEM *beken_semaphore_t;
typedef const char *beken_thread_t;
typedef void *beken_thread_arg_t;
typedef void *beken_queue_t;

int rtos_init_mutex(beken_mutex_t *mutex);
int rtos_deinit_mutex(beken_mutex_t *mutex);
int rtos_lock_mutex(beken_mutex_t *mutex);
int rtos_lock_mutex_timeout(beken_mutex_t *mutex, uint32_t timeout_ms);
int rtos_trylock_mutex(beken_mutex_t *mutex);
int rtos_unlock_mutex(beken_mutex_t *mutex);

int rtos_init_semaphore(beken_semaphore_t *semaphore, int count);
int rtos_deinit_semaphore(beken_semaphore_t *semaphore);
int rtos_get_semaphore(beken_semaphore_t *semaphore, uint32_t timeout_ms);
int rtos_set_semaphore(beken_semaphore_t *semaphore);

int rtos_init_queue(beken_queue_t *queue, const char *name,
                    uint32_t item_size, uint32_t item_count);
int rtos_deinit_queue(beken_queue_t *queue);
int rtos_push_to_queue(beken_queue_t *queue, void *item, uint32_t timeout_ms);
int rtos_pop_from_queue(beken_queue_t *queue, void *item, uint32_t timeout_ms);

int rtos_create_thread(beken_thread_t *thread, uint8_t priority,
                       const char *name, void (*entry)(void *argument),
                       uint32_t stack_bytes, void *argument);
int rtos_create_psram_thread(beken_thread_t *thread, uint8_t priority,
                             const char *name, void (*entry)(void *argument),
                             uint32_t stack_bytes, void *argument);
int rtos_create_sram_thread(beken_thread_t *thread, uint8_t priority,
                            const char *name, void (*entry)(void *argument),
                            uint32_t stack_bytes, void *argument);
int rtos_delete_thread(beken_thread_t *thread);

uint32_t rtos_get_time(void);
void rtos_delay_milliseconds(uint32_t milliseconds);

uint32_t rtos_get_free_heap_size(void);
uint32_t rtos_get_minimum_free_heap_size(void);
uint32_t rtos_get_psram_free_heap_size(void);
uint32_t rtos_get_psram_minimum_free_heap_size(void);

uint32_t rtos_enter_critical(void);
void rtos_exit_critical(uint32_t token);

#endif
