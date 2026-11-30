#ifndef XIAOTAI_COMPAT_STDATOMIC_H
#define XIAOTAI_COMPAT_STDATOMIC_H

/* Minimal C11 atomics for the pi32v2 toolchain.
 *
 * The toolchain's stdatomic.h references least/fast integer typedefs that its
 * stdint.h does not provide. The product only needs load/store/exchange/
 * compare-exchange/fetch-add on scalar counters and flags, so define the
 * atomic types as volatile scalars and lower every operation to the compiler
 * builtins (single-core, seq_cst by default). */

#include <stdbool.h>

typedef volatile int atomic_int;
typedef volatile unsigned int atomic_uint;
typedef volatile unsigned int atomic_uint_fast32_t;
typedef volatile unsigned int atomic_uintptr_t;
typedef volatile unsigned char atomic_bool;
typedef volatile unsigned char atomic_flag;

#define ATOMIC_VAR_INIT(value) (value)
#define ATOMIC_FLAG_INIT 0
#define ATOMIC_BOOL_LOCK_FREE 1
#define ATOMIC_INT_LOCK_FREE 1

typedef enum {
    memory_order_relaxed = __ATOMIC_RELAXED,
    memory_order_consume = __ATOMIC_CONSUME,
    memory_order_acquire = __ATOMIC_ACQUIRE,
    memory_order_release = __ATOMIC_RELEASE,
    memory_order_acq_rel = __ATOMIC_ACQ_REL,
    memory_order_seq_cst = __ATOMIC_SEQ_CST,
} memory_order;

#define atomic_init(object, value) (*(object) = (value))

#define atomic_load(object) \
    __atomic_load_n((object), __ATOMIC_SEQ_CST)
#define atomic_load_explicit(object, order) \
    __atomic_load_n((object), (order))
#define atomic_store(object, desired) \
    __atomic_store_n((object), (desired), __ATOMIC_SEQ_CST)
#define atomic_store_explicit(object, desired, order) \
    __atomic_store_n((object), (desired), (order))
#define atomic_exchange(object, desired) \
    __atomic_exchange_n((object), (desired), __ATOMIC_SEQ_CST)
#define atomic_exchange_explicit(object, desired, order) \
    __atomic_exchange_n((object), (desired), (order))
#define atomic_fetch_add(object, operand) \
    __atomic_fetch_add((object), (operand), __ATOMIC_SEQ_CST)
#define atomic_fetch_add_explicit(object, operand, order) \
    __atomic_fetch_add((object), (operand), (order))
#define atomic_compare_exchange_strong(object, expected, desired) \
    __atomic_compare_exchange_n((object), (expected), (desired), 0, \
                                __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
#define atomic_compare_exchange_strong_explicit(object, expected, desired, \
                                                success, failure) \
    __atomic_compare_exchange_n((object), (expected), (desired), 0, \
                                (success), (failure))
#define atomic_flag_test_and_set(object) \
    __atomic_test_and_set((object), __ATOMIC_SEQ_CST)
#define atomic_flag_test_and_set_explicit(object, order) \
    __atomic_test_and_set((object), (order))
#define atomic_flag_clear(object) \
    __atomic_clear((object), __ATOMIC_SEQ_CST)
#define atomic_flag_clear_explicit(object, order) \
    __atomic_clear((object), (order))

#endif
