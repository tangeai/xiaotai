// SPDX-License-Identifier: MIT
#include "render_context.h"
#include <string.h>
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"

static xiaotai_task_t renderer;

bool xt_render_bind(void)
{
    return xiaotai_task_borrow_current(&renderer) == XIAOTAI_OK;
}

bool xt_render_is_current(void)
{
    return xiaotai_task_is_current(&renderer);
}

uint64_t ui_platform_millis(void)
{
    int64_t us = xiaotai_time_us();
    return us > 0 ? (uint64_t)us / 1000u : 0;
}

void ui_platform_pause(unsigned millis)
{
    if (millis) xiaotai_delay_ms(millis > 25 ? 25 : millis);
}

void *xt_surface_pixels(size_t count, size_t pixel_bytes)
{
    if (!pixel_bytes || !count || count > SIZE_MAX / pixel_bytes) return NULL;
    return xiaotai_mem_calloc(XIAOTAI_MEM_BULK, count, pixel_bytes);
}

void xt_surface_free(void *pixels)
{
    xiaotai_mem_free(pixels);
}

/* The allocator contract has no realloc. Prefix the size without reducing
 * alignment, and account for both allocations while copying. */
typedef union {
    max_align_t alignment;
    size_t bytes;
} UiBlock;

void *xt_ui_alloc(size_t bytes)
{
    if (!bytes || bytes > SIZE_MAX - sizeof(UiBlock)) return NULL;
    UiBlock *header = xiaotai_mem_alloc(XIAOTAI_MEM_BULK, sizeof(*header) + bytes);
    if (!header) return NULL;
    header->bytes = bytes;
    return header + 1;
}

void xt_ui_free(void *block)
{
    if (block) xiaotai_mem_free((UiBlock *)block - 1);
}

void *xt_ui_resize(void *block, size_t bytes)
{
    if (!bytes) {
        xt_ui_free(block);
        return NULL;
    }
    if (!block) return xt_ui_alloc(bytes);
    UiBlock *header = (UiBlock *)block - 1;
    if (bytes <= header->bytes) return block;
    void *larger = xt_ui_alloc(bytes);
    if (larger) {
        memcpy(larger, block, header->bytes);
        xt_ui_free(block);
    }
    return larger;
}
