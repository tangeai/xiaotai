// SPDX-License-Identifier: MIT
/* Port diagnostics on Beken BK7258 (Armino SMP). */
#include "xiaotai/port/sys.h"

#include <FreeRTOS.h>
#include <task.h>
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

#define BK_TASK_LIST_SLACK 4U

void xiaotai_port_report(xiaotai_port_write_fn_t write, void *ctx)
{
    (void)write;
    (void)ctx;
}

xiaotai_err_t xiaotai_port_probe(const char *name, xiaotai_port_write_fn_t write, void *ctx)
{
    (void)name;
    (void)write;
    (void)ctx;
    return XIAOTAI_ERR_NOT_FOUND;
}

const char *const *xiaotai_port_probes(void)
{
    static const char *const none[] = {NULL};
    return none;
}

xiaotai_err_t xiaotai_task_list(xiaotai_task_info_t *tasks, size_t capacity, size_t *count)
{
    if (!count || (capacity && !tasks)) return XIAOTAI_ERR_INVALID_ARG;
    *count = 0U;
#if defined(configUSE_TRACE_FACILITY) && configUSE_TRACE_FACILITY
    const UBaseType_t room = uxTaskGetNumberOfTasks() + BK_TASK_LIST_SLACK;
    TaskStatus_t *status =
        (TaskStatus_t *)xiaotai_mem_calloc(XIAOTAI_MEM_BULK, room, sizeof(*status));
    if (!status) return XIAOTAI_ERR_NO_MEM;
    const UBaseType_t found = uxTaskGetSystemState(status, room, NULL);
    if (found == 0U) {
        xiaotai_mem_free(status);
        return XIAOTAI_FAIL;
    }
    for (UBaseType_t i = 0U; i < found && i < capacity; ++i) {
        xiaotai_task_info_t *info = &tasks[i];
        memset(info, 0, sizeof(*info));
        if (status[i].pcTaskName) {
            strncpy(info->name, status[i].pcTaskName, sizeof(info->name) - 1U);
        }
        info->stack_min_free = (uint32_t)status[i].usStackHighWaterMark * (uint32_t)sizeof(StackType_t);
        info->priority = (unsigned)status[i].uxCurrentPriority;
        info->core = XIAOTAI_CORE_ANY;
    }
    *count = (size_t)found;
    xiaotai_mem_free(status);
    return XIAOTAI_OK;
#else
    return XIAOTAI_ERR_NOT_SUPPORTED;
#endif
}
