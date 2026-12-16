// SPDX-License-Identifier: MIT
/* xiaotai/port/atomic.h follows XIAOTAI_PORT_ATOMIC_HEADER. */
#include "xiaotai/port/atomic.h"

#include <assert.h>
#include <stdio.h>

#ifndef XIAOTAI_ATOMIC_SHIM_TEST_SEEN
#error "xiaotai/port/atomic.h ignored XIAOTAI_PORT_ATOMIC_HEADER"
#endif

int main(void)
{
    atomic_uint counter = 0;
    atomic_fetch_add(&counter, 2u);
    assert(atomic_load(&counter) == 2u);
    puts("port_atomic_shim: ok");
    return 0;
}
