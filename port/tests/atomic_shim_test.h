// SPDX-License-Identifier: MIT
#pragma once
/* Stand-in replacement for <stdatomic.h>: proves that xiaotai/port/atomic.h
 * includes the configured header instead of the compiler's. */
#include <stdatomic.h>
#define XIAOTAI_ATOMIC_SHIM_TEST_SEEN 1
