/* SPDX-License-Identifier: MIT */
/* Cortex-M33 (ARMv8-M 32-bit) GCC libatomic 64-bit runtime helpers.
 * gcc-arm-none-eabi 10.3 does not ship libatomic.a for armv8-m.main; C11
 * _Atomic 64-bit accesses emit __atomic_*_8 calls satisfied here via the
 * SMP-safe Armino FreeRTOS critical section.
 */

#include <stdbool.h>
#include <stdint.h>

#include <os/os.h>

uint64_t __atomic_load_8(const volatile void *mem, int model)
{
    (void)model;
    const uint32_t flags = rtos_enter_critical();
    const uint64_t val = *(const volatile uint64_t *)mem;
    rtos_exit_critical(flags);
    return val;
}

void __atomic_store_8(volatile void *mem, uint64_t val, int model)
{
    (void)model;
    const uint32_t flags = rtos_enter_critical();
    *(volatile uint64_t *)mem = val;
    rtos_exit_critical(flags);
}

uint64_t __atomic_exchange_8(volatile void *mem, uint64_t val, int model)
{
    (void)model;
    const uint32_t flags = rtos_enter_critical();
    const uint64_t prev = *(volatile uint64_t *)mem;
    *(volatile uint64_t *)mem = val;
    rtos_exit_critical(flags);
    return prev;
}

bool __atomic_compare_exchange_8(volatile void *mem, void *expected,
                                 uint64_t desired, bool weak,
                                 int success_model, int failure_model)
{
    (void)weak;
    (void)success_model;
    (void)failure_model;
    const uint32_t flags = rtos_enter_critical();
    const uint64_t cur = *(volatile uint64_t *)mem;
    const uint64_t exp = *(const uint64_t *)expected;
    bool ok = false;
    if (cur == exp) {
        *(volatile uint64_t *)mem = desired;
        ok = true;
    } else {
        *(uint64_t *)expected = cur;
    }
    rtos_exit_critical(flags);
    return ok;
}

uint64_t __atomic_fetch_add_8(volatile void *mem, uint64_t val, int model)
{
    (void)model;
    const uint32_t flags = rtos_enter_critical();
    const uint64_t prev = *(volatile uint64_t *)mem;
    *(volatile uint64_t *)mem = prev + val;
    rtos_exit_critical(flags);
    return prev;
}

uint64_t __atomic_fetch_sub_8(volatile void *mem, uint64_t val, int model)
{
    (void)model;
    const uint32_t flags = rtos_enter_critical();
    const uint64_t prev = *(volatile uint64_t *)mem;
    *(volatile uint64_t *)mem = prev - val;
    rtos_exit_critical(flags);
    return prev;
}
