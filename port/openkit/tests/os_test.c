// SPDX-License-Identifier: MIT
#include "xiaotai/port/os.h"
#include <assert.h>

void test_interrupt(bool on, uint32_t tick);

int main(void)
{
    xiaotai_critical_t lock;
    xiaotai_critical_init(&lock);
    xiaotai_critical_enter(&lock);
    xiaotai_critical_exit(&lock);
    test_interrupt(true, UINT32_MAX - 4);
    xiaotai_critical_enter(&lock);
    xiaotai_critical_exit(&lock);
    int64_t before = xiaotai_time_us();
    test_interrupt(true, 2);
    assert(xiaotai_time_us() - before == 7000);
    test_interrupt(false, 0);

    xiaotai_queue_t queue;
    unsigned value = 8, copy = 0;
    assert(xiaotai_queue_init(&queue, 0, 4, XIAOTAI_MEM_BULK) == XIAOTAI_ERR_INVALID_ARG);
    assert(!xiaotai_queue_init(&queue, 1, sizeof(value), XIAOTAI_MEM_BULK));
    assert(xiaotai_queue_send(&queue, &value, 0));
    assert(!xiaotai_queue_send(&queue, &value, 0));
    value = 55;
    xiaotai_queue_overwrite(&queue, &value);
    assert(xiaotai_queue_count(&queue) == 1);
    assert(xiaotai_queue_receive(&queue, &copy, 0) && copy == 55);
    assert(!xiaotai_queue_receive(&queue, &copy, 1));
    xiaotai_queue_deinit(&queue);
    xiaotai_signal_t signal;
    assert(!xiaotai_signal_init(&signal));
    assert(!xiaotai_signal_take(&signal, 0));
    test_interrupt(true, 0);
    xiaotai_signal_give_from_isr(&signal);
    test_interrupt(false, 0);
    xiaotai_signal_give(&signal);
    assert(xiaotai_signal_take(&signal, 0) && !xiaotai_signal_take(&signal, 0));
    xiaotai_signal_deinit(&signal);
    assert(xiaotai_task_current_stack_free() == 123 * sizeof(uint32_t));
    return 0;
}
