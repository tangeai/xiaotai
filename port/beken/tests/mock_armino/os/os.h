// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stddef.h>
#include <stdint.h>

#define BEKEN_WAIT_FOREVER 0xFFFFFFFFU

typedef void *beken_thread_t;
typedef void *beken_mutex_t;
typedef void *beken_semaphore_t;
typedef void *beken_queue_t;
typedef void *beken_thread_arg_t;
typedef void (*beken_thread_function_t)(beken_thread_arg_t arg);

size_t rtos_get_total_heap_size(void);
size_t rtos_get_free_heap_size(void);
size_t rtos_get_minimum_free_heap_size(void);
size_t rtos_get_psram_total_heap_size(void);
size_t rtos_get_psram_free_heap_size(void);
size_t rtos_get_psram_minimum_free_heap_size(void);

bk_err_t rtos_create_sram_thread(beken_thread_t *thread, uint8_t priority, const char *name,
                                 beken_thread_function_t function, uint32_t stack_size,
                                 beken_thread_arg_t arg);
bk_err_t rtos_create_thread(beken_thread_t *thread, uint8_t priority, const char *name,
                            beken_thread_function_t function, uint32_t stack_size,
                            beken_thread_arg_t arg);
bk_err_t rtos_create_psram_thread(beken_thread_t *thread, uint8_t priority, const char *name,
                                  beken_thread_function_t function, uint32_t stack_size,
                                  beken_thread_arg_t arg);
bk_err_t rtos_delete_thread(beken_thread_t *thread);
void rtos_delay_milliseconds(uint32_t num_ms);
int rtos_is_in_interrupt_context(void);

bk_err_t rtos_init_mutex(beken_mutex_t *mutex);
bk_err_t rtos_trylock_mutex(beken_mutex_t *mutex);
bk_err_t rtos_lock_mutex(beken_mutex_t *mutex);
bk_err_t rtos_lock_mutex_timeout(beken_mutex_t *mutex, uint32_t timeout_ms);
bk_err_t rtos_unlock_mutex(beken_mutex_t *mutex);
bk_err_t rtos_deinit_mutex(beken_mutex_t *mutex);

bk_err_t rtos_init_semaphore(beken_semaphore_t *semaphore, int maxCount);
bk_err_t rtos_set_semaphore(beken_semaphore_t *semaphore);
bk_err_t rtos_get_semaphore(beken_semaphore_t *semaphore, uint32_t timeout_ms);
bk_err_t rtos_deinit_semaphore(beken_semaphore_t *semaphore);

bk_err_t rtos_init_queue(beken_queue_t *queue, const char *name, uint32_t message_size,
                         uint32_t number_of_messages);
bk_err_t rtos_push_to_queue(beken_queue_t *queue, void *message, uint32_t timeout_ms);
bk_err_t rtos_pop_from_queue(beken_queue_t *queue, void *message, uint32_t timeout_ms);
bk_err_t rtos_reset_queue(beken_queue_t *queue);
bk_err_t rtos_deinit_queue(beken_queue_t *queue);

uint32_t rtos_enter_critical(void);
void rtos_exit_critical(uint32_t flags);
