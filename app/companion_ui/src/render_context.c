// SPDX-License-Identifier: MIT
#include "render_context.h"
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
