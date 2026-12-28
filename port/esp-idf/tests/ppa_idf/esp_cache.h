// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include "esp_err.h"

#define ESP_CACHE_MSYNC_FLAG_DIR_C2M (1 << 0)
#define ESP_CACHE_MSYNC_FLAG_DIR_M2C (1 << 1)

esp_err_t esp_cache_msync(void *addr, size_t size, int flags);
#define ESP_CACHE_MSYNC_FLAG_TYPE_DATA (1 << 2)
#define ESP_CACHE_MSYNC_FLAG_UNALIGNED (1 << 3)
