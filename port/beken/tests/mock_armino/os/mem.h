// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>

void *os_malloc(size_t size);
void os_free(void *ptr);
void *psram_malloc(size_t size);
void psram_free(void *ptr);
