// SPDX-License-Identifier: MIT
#include "fpu_mock.h"
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <pthread.h>
#include <sched.h>
#include <stdlib.h>
#undef NDEBUG
#include <assert.h>

enum fpu_mode fpu_mode;
_Thread_local bool on_worker;
unsigned tasks;
static unsigned jobs, semaphores, exits;
static atomic_bool waiting, returned;
static pthread_t thread;
static bool pending;
static void (*run)(void *);
static void *context;

int xPortInIsrContext(void) { return fpu_mode == ISR; }
int xTaskGetSchedulerState(void) { return fpu_mode == SUSPENDED ? 0 : taskSCHEDULER_RUNNING; }
unsigned uxTaskPriorityGet(void *task) { assert(!task); return 7; }

void *heap_caps_malloc(size_t size, unsigned caps)
{
    assert(!on_worker && !jobs && caps == (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (fpu_mode == NO_JOB) return NULL;
    ++jobs;
    return malloc(size);
}

void heap_caps_free(void *ptr)
{
    assert(jobs == 1 && !semaphores);
    --jobs;
    free(ptr);
}

SemaphoreHandle_t xSemaphoreCreateBinaryStatic(StaticSemaphore_t *storage)
{
    if (fpu_mode == NO_SEM) return NULL;
    ++semaphores;
    atomic_init(&storage->ready, false);
    return storage;
}

void vSemaphoreDelete(SemaphoreHandle_t sem)
{
    assert(sem && semaphores == 1);
    assert(fpu_mode == NO_TASK || (on_worker == (fpu_mode == WAIT_FIRST)) || fpu_mode == RACE);
    --semaphores;
}

int xSemaphoreGive(SemaphoreHandle_t sem)
{
    assert(on_worker);
    sem->ready = true;
    /* Force the caller to return while Give still owns the semaphore. */
    if (fpu_mode == WAIT_FIRST) while (!returned) sched_yield();
    assert(sem->ready);
    return pdTRUE;
}

int xSemaphoreTake(SemaphoreHandle_t sem, int ticks)
{
    assert(!on_worker && ticks == portMAX_DELAY);
    if (fpu_mode == WAIT_FIRST) assert(!sem->ready);
    waiting = true;
    while (!sem->ready) sched_yield();
    return pdTRUE;
}

static void *worker(void *unused)
{
    (void)unused;
    on_worker = true;
    if (fpu_mode == WAIT_FIRST) while (!waiting) sched_yield();
    run(context);
    return NULL;
}

void vTaskDeleteWithCaps(void *task)
{
    assert(on_worker && !task);
    ++exits;
}

int xTaskCreatePinnedToCoreWithCaps(void (*entry)(void *), const char *name, unsigned stack,
                                    void *arg, unsigned priority, void *handle, int core, unsigned caps)
{
    assert(name && stack == 8192 && priority == 7 && !handle && core == 1 && !pending && !on_worker);
    assert(caps == (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (fpu_mode == NO_TASK) return 0;
    ++tasks;
    run = entry;
    context = arg;
    waiting = returned = false;
    assert(!pthread_create(&thread, NULL, worker, NULL));
    if (fpu_mode == EARLY) {
        assert(!pthread_join(thread, NULL));
        assert(jobs == 1 && semaphores == 1);
    } else pending = true;
    return pdPASS;
}

void finish_worker(void)
{
    if (pending) {
        returned = true;
        assert(!pthread_join(thread, NULL));
        pending = false;
    }
    assert(tasks == exits && !jobs && !semaphores);
}
