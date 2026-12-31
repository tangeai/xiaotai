// SPDX-License-Identifier: MIT
/* esp32s3-idf6.1, esp32p4-idf6.1 and esp32s31-idf6.1 2.6.3 only. rtc_thread_loop closes its own handle
 * before returning. The archive's task_entry sweeps other closed handles,
 * even if their owners have not yet returned to task_entry. Keep them
 * joinable instead. The SDK's join waits for the exit semaphore, unlinks
 * under the SDK lock and frees exactly once. Never join on the exiting task. */
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

extern void __real_SA_platInit(void);
extern void SA_ThreadWaitUntilTerminate(void *handle);

static QueueHandle_t exits;

static void join_exits(void *arg)
{
    (void)arg;
    void *handle;
    for (;;) {
        if (xQueueReceive(exits, &handle, portMAX_DELAY) == pdTRUE) {
            SA_ThreadWaitUntilTerminate(handle);
        }
    }
}

void __wrap_SA_platInit(void)
{
    /* TiRtcInit is owner-serialized. The archive's platform init creates
     * just the static list mutex. Never reset it under a pending join. */
    if (exits) return;
    __real_SA_platInit();
    static StaticQueue_t queue;
    static uint8_t storage[16 * sizeof(void *)];
    static StaticTask_t task;
    static StackType_t stack[2048];
    exits = xQueueCreateStatic(16, sizeof(void *), storage, &queue);
    configASSERT(exits);
    TaskHandle_t worker = xTaskCreateStatic(join_exits, "rtc_join", sizeof(stack), NULL, 3, stack, &task);
    configASSERT(worker);
    (void)worker;
}

void __wrap_SA_ThreadCloseHandle(void *handle)
{
    /* Backpressure on exit only. Never drop a join or detach a live task. */
    while (xQueueSend(exits, &handle, portMAX_DELAY) != pdTRUE) {}
}
