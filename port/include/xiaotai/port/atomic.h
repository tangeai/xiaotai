// SPDX-License-Identifier: MIT
#pragma once
/* C11 atomics for code above the port. Include this header instead of
 * <stdatomic.h>: a toolchain whose C library lacks a usable <stdatomic.h>
 * (or a core without the atomic instructions it needs) points
 * XIAOTAI_PORT_ATOMIC_HEADER at a replacement with the same names, and no
 * caller changes. By default the compiler's own header is used. */
#ifdef XIAOTAI_PORT_ATOMIC_HEADER
#include XIAOTAI_PORT_ATOMIC_HEADER
#else
#include <stdatomic.h>
#endif
