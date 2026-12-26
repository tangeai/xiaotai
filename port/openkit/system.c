// SPDX-License-Identifier: MIT
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#include "xiaotai/port/sys.h"

#include "liot_os.h"
#include "liot_power.h"

bool xiaotai_in_isr(void)
{
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    return ipsr != 0;
}

/* Use only the SDK application heap. Device DMA buffers and PSRAM remain
 * owned by their existing audio/video drivers, never by the framework. */
static bool supported(xiaotai_mem_kind_t kind)
{
    return kind == XIAOTAI_MEM_BULK || kind == XIAOTAI_MEM_INTERNAL;
}

void *xiaotai_mem_alloc(xiaotai_mem_kind_t kind, size_t size)
{
    return supported(kind) && size ? liot_rtos_malloc(size) : NULL;
}

void *xiaotai_mem_calloc(xiaotai_mem_kind_t kind, size_t count, size_t size)
{
    if (!supported(kind) || !count || !size || count > SIZE_MAX / size) return NULL;
    return liot_rtos_calloc(count, size);
}

void xiaotai_mem_free(void *pointer)
{
    if (pointer) liot_rtos_free(pointer);
}

void xiaotai_mem_stats(xiaotai_mem_kind_t kind, xiaotai_mem_stats_t *stats)
{
    if (!stats) return;
    *stats = (xiaotai_mem_stats_t){0};
    if (supported(kind)) {
        stats->total = liot_xPortGetTotalHeapSize();
        stats->free = liot_xPortGetFreeHeapSize();
        stats->minimum_free = liot_xPortGetMinimumEverFreeHeapSize();
        stats->largest_block = liot_xPortGetMaximumFreeBlockSize();
    }
}

xiaotai_err_t xiaotai_task_list(xiaotai_task_info_t *tasks, size_t capacity, size_t *count)
{
    if (!count || (capacity && !tasks)) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

void xiaotai_restart(void)
{
    (void)liot_power_reset(LIOT_RESET_NORMAL);
    for (;;) liot_rtos_task_sleep_ms(1000);
}

/* OpenKit exposes a trace sink but no adjustable SDK log threshold. Leave
 * existing board services alone. The application gate lives in log_gate.c. */
uint8_t xiaotai_log_system_level_max(void) { return XIAOTAI_LOG_LEVEL_OFF; }
uint8_t xiaotai_log_system_level(void) { return XIAOTAI_LOG_LEVEL_OFF; }
xiaotai_err_t xiaotai_log_set_system_level(uint8_t level)
{
    return level == XIAOTAI_LOG_LEVEL_OFF ? XIAOTAI_OK : XIAOTAI_ERR_INVALID_ARG;
}

void xiaotai_log_start(void)
{
    /* liot_trace is already available when user_main is called. */
}

void xiaotai_log_quiet_for_restart(void)
{
    if (xiaotai_log_level() > XIAOTAI_LOG_LEVEL_ERROR)
        (void)xiaotai_log_set_level(XIAOTAI_LOG_LEVEL_ERROR);
}
