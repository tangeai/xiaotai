// SPDX-License-Identifier: MIT
#pragma once
#include <stdlib.h>
#define MALLOC_CAP_DMA 1
static inline void *heap_caps_malloc(size_t size, unsigned caps)
{
    (void)caps;
    return malloc(size);
}
