// SPDX-License-Identifier: MIT
#pragma once
#define MALLOC_CAP_8BIT 1
#define MALLOC_CAP_INTERNAL 2
#define MALLOC_CAP_SPIRAM 4
#define MALLOC_CAP_DMA 8
#include <stddef.h>
size_t heap_caps_get_free_size(unsigned caps);
size_t heap_caps_get_largest_free_block(unsigned caps);
void *heap_caps_malloc(size_t size, unsigned caps);
void heap_caps_free(void *ptr);
