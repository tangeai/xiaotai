// SPDX-License-Identifier: MIT
#pragma once
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

#define ASSERT_HOST(expr) do { \
    if (!(expr)) { fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #expr); abort(); } \
} while (0)

/* Older fixtures also execute setup and teardown inside assertions. */
#ifdef NDEBUG
#undef assert
#define assert(expr) ASSERT_HOST(expr)
#endif
