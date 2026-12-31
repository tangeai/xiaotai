// SPDX-License-Identifier: MIT
/* Regression test: host test executables must always compile with -UNDEBUG so
 * assert() checks remain active under Release or explicit -DNDEBUG builds. */
#ifdef NDEBUG
#error "xiaotai_host_test targets must undefine NDEBUG so assert() stays active"
#endif

#include <assert.h>

int main(void)
{
    volatile int executed = 0;
    assert(++executed == 1);
    return executed == 1 ? 0 : 1;
}
