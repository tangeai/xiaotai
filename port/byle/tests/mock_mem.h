// SPDX-License-Identifier: MIT
#pragma once
#include "mock_time.h"
#include <stddef.h>

void *mock_heap_alloc(size_t size);
void mock_heap_free(void *ptr);
#define BYLE_HEAP_ALLOC mock_heap_alloc
#define BYLE_HEAP_FREE mock_heap_free
void *dma_malloc(size_t size);
void dma_free(void *ptr);

static inline unsigned xPortGetFreeHeapSize(void) { return 98304; }
static inline unsigned xPortGetMinimumEverFreeHeapSize(void) { return 73728; }
static inline unsigned xPortGetPhysiceMemorySize(void) { return 27648; }
