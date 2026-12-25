// SPDX-License-Identifier: MIT
#pragma once

/* The pi32 Clang 4.0.1 C11 header uses fixed-width types before declaring
 * them. Keep its builtins and memory orders, backed by r3-large compiler-rt. */
#include <stdint.h>
#include <stdatomic.h>

_Static_assert(sizeof(atomic_uchar) == 1, "BR28 byte atomic ABI");
_Static_assert(sizeof(atomic_int) == 4 && _Alignof(atomic_int) >= 4,
               "BR28 signed word atomic ABI");
_Static_assert(sizeof(atomic_uint) == 4 && _Alignof(atomic_uint) >= 4,
               "BR28 unsigned word atomic ABI");
