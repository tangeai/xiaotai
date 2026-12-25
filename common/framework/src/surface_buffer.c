// SPDX-License-Identifier: MIT
#include "xiaotai/surface.h"
#include "xiaotai/port/mem.h"

void *xt_surface_pixels(size_t count, size_t pixel_bytes)
{
    if (!pixel_bytes || !count || count > SIZE_MAX / pixel_bytes) return NULL;
    return xiaotai_mem_calloc(XIAOTAI_MEM_BULK, count, pixel_bytes);
}

void xt_surface_free(void *pixels)
{
    xiaotai_mem_free(pixels);
}
