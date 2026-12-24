// SPDX-License-Identifier: MIT
#pragma once
#include <common/bk_err.h>
#include <stddef.h>
#include <stdint.h>

size_t rtos_get_total_heap_size(void);
size_t rtos_get_free_heap_size(void);
size_t rtos_get_minimum_free_heap_size(void);
size_t rtos_get_psram_total_heap_size(void);
size_t rtos_get_psram_free_heap_size(void);
size_t rtos_get_psram_minimum_free_heap_size(void);
