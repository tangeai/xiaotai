// SPDX-License-Identifier: MIT
#include "fpu_runner.h"
#if XT_S3_FPU_ISOLATE
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/err.h"
#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

typedef struct {
    StaticSemaphore_t storage;
    SemaphoreHandle_t done;
    int (*callback)(void *);
    void *arg;
    int result;
    atomic_uint refs;
} fpu_job_t;

static void release_job(fpu_job_t *job)
{
    if (atomic_fetch_sub(&job->refs, 1) == 1) {
        vSemaphoreDelete(job->done);
        heap_caps_free(job);
    }
}

static void fpu_task(void *arg)
{
    fpu_job_t *job = arg;
    job->result = job->callback(job->arg);
    /* The caller can finish and release its reference inside Give. */
    xSemaphoreGive(job->done);
    release_job(job);
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    /* IDF 6.1.1 delegates self-deletion to a temporary cleanup task.
     * Plain vTaskDelete would leak the statically created stack and TCB. */
    vTaskDeleteWithCaps(NULL);
#else
    vTaskDelete(NULL);
#endif
}

int xt_fpu_run(int (*callback)(void *), void *arg)
{
    if (xPortInIsrContext() || xTaskGetSchedulerState() != taskSCHEDULER_RUNNING)
        return XIAOTAI_ERR_INVALID_STATE;

    fpu_job_t *job = heap_caps_malloc(sizeof(*job), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!job) return XIAOTAI_ERR_NO_MEM;
    job->done = xSemaphoreCreateBinaryStatic(&job->storage);
    if (!job->done) {
        heap_caps_free(job);
        return XIAOTAI_ERR_NO_MEM;
    }
    job->callback = callback;
    job->arg = arg;
    job->result = XIAOTAI_FAIL;
    atomic_init(&job->refs, 2); /* The worker can exit before create returns. */

    /* These audio operations never disable the flash cache. Keep
     * the stack out of the AEC internal budget and IRQ allocation on CPU1. */
    enum { stack_bytes = 8192, core = 1 };
    const UBaseType_t priority = uxTaskPriorityGet(NULL);
#if CONFIG_FREERTOS_TASK_CREATE_ALLOW_EXT_MEM
    BaseType_t created = xTaskCreatePinnedToCoreWithCaps(fpu_task, "xt_fpu", stack_bytes, job,
        priority, NULL, core, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
#else
    BaseType_t created = xTaskCreatePinnedToCore(fpu_task, "xt_fpu", stack_bytes, job, priority, NULL, core);
#endif
    if (created != pdPASS) {
        vSemaphoreDelete(job->done);
        heap_caps_free(job);
        return XIAOTAI_ERR_NO_MEM;
    }
    /* Even an aborted delay must not let borrowed arguments go out of scope. */
    while (xSemaphoreTake(job->done, portMAX_DELAY) != pdTRUE) {}
    int result = job->result;
    release_job(job);
    return result;
}
#endif
