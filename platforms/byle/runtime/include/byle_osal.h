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

void byle_reap_threads(void);
void byle_reaper_guard(void);
int byle_wait_thread_deleted(const char *name, uint32_t timeout_ms);
void byle_log_thread_balance(void);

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

int byle_create_cpu1_thread(beken_thread_t *thread, uint8_t priority,
                            const char *name, void (*entry)(void *argument),
                            uint32_t stack_bytes, void *argument);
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
/* Keep backing pages for the Opus playback stack and in-flight I/O. The BR28
 * scheduler remaps a task's whole stack window when it switches back in, so the
 * largest task stack (24 KiB Opus playback, see xiaotai_audio.c) is also the
 * transient page requirement this reserve protects. */
#define BYLE_MEDIA_PHYSICAL_RESERVE_BYTES (64U * 1024U)
/* Session RX uses a lower reserve than idle. Keep headroom above the
 * 24 KiB reserved Opus playback stack while the page drain is investigated.
 * Build 70 still asserted with this floor, so it is only an RX guard. */
#define BYLE_MEDIA_SESSION_PHYSICAL_FLOOR_BYTES (32U * 1024U)
/* Accepted uplink frames allocate later. Protect the 24 KiB playback stack
 * window plus 8 KiB guard, then preflight the frame cost before admission. */
#define BYLE_MEDIA_SESSION_UPLINK_FLOOR_BYTES (32U * 1024U)
/* These floors apply to the real free heap used by RX. The SDK watermark
 * value is recorded separately and is not used to throttle reception. */
#define BYLE_MEDIA_SESSION_SDK_HEAP_FLOOR_BYTES (8U * 1024U)
/* Idle threshold for the same heap, unchanged. */
#define BYLE_MEDIA_SDK_HEAP_RESERVE_BYTES (30U * 1024U)

uint32_t byle_get_free_physical_bytes(void);
void byle_log_stack_snapshot(const char *stage);
void byle_log_runtime_memory(const char *stage);
void byle_log_task_stack(const char *stage);
void byle_watch_playback_stack(bool enabled);

uint32_t rtos_enter_critical(void);
void rtos_exit_critical(uint32_t token);

#endif
