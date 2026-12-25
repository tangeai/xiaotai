// SPDX-License-Identifier: MIT
/* Portable LVGL 9.5.0 surface adapter consuming ONLY xiaotai/ui_surface.h.
 * No HAL, video, MIPI-DSI, PPA, or chip SDK dependencies. */
#include "lvgl/ui_lvgl_private.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

#include <string.h>

enum { PORT_STRIP_ROWS = 16, HOST_PREVIEW_DISPLAYS = 2 };

#ifndef XIAOTAI_UI_HOST_PREVIEW
#define XIAOTAI_UI_HOST_PREVIEW 1
#endif

#if XIAOTAI_UI_HOST_PREVIEW
static struct {
    uint16_t width, height;
    uint8_t *rgb;
} s_preview[HOST_PREVIEW_DISPLAYS];

static void preview_store(const ui_display_t *display, const lv_area_t *area, const uint8_t *data, uint8_t bpp)
{
    const uint8_t index = display->host.index;
    const xiaotai_ui_surface_t *desc = &display->surface;
    if (index >= HOST_PREVIEW_DISPLAYS) return;
    if (!s_preview[index].rgb || s_preview[index].width != desc->width || s_preview[index].height != desc->height) {
        xiaotai_mem_free(s_preview[index].rgb);
        s_preview[index].rgb = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, (size_t)desc->width * desc->height, 3U);
        if (!s_preview[index].rgb) return;
        s_preview[index].width = desc->width;
        s_preview[index].height = desc->height;
    }
    const int32_t width = lv_area_get_width(area);
    for (int32_t y = area->y1; y <= area->y2; ++y) {
        const uint8_t *src = data + (size_t)(y - area->y1) * (size_t)width * bpp;
        uint8_t *dst = s_preview[index].rgb + ((size_t)y * desc->width + (size_t)area->x1) * 3U;
        for (int32_t x = 0; x < width; ++x, src += bpp, dst += 3) {
            if (bpp == 2U) {
                const uint16_t px = (uint16_t)(src[0] | (src[1] << 8));
                dst[0] = (uint8_t)(((px >> 11) & 0x1fU) * 255U / 31U);
                dst[1] = (uint8_t)(((px >> 5) & 0x3fU) * 255U / 63U);
                dst[2] = (uint8_t)((px & 0x1fU) * 255U / 31U);
            } else {
                dst[0] = src[2]; /* LVGL RGB888 is B-G-R */
                dst[1] = src[1];
                dst[2] = src[0];
            }
        }
    }
}

bool xiaotai_ui_host_preview(uint8_t display, uint16_t *width, uint16_t *height, const uint8_t **rgb888)
{
    if (display >= HOST_PREVIEW_DISPLAYS || !s_preview[display].rgb || !width || !height || !rgb888) return false;
    *width = s_preview[display].width;
    *height = s_preview[display].height;
    *rgb888 = s_preview[display].rgb;
    return true;
}
#else
static void preview_store(const ui_display_t *display, const lv_area_t *area, const uint8_t *data, uint8_t bpp)
{
    (void)display;
    (void)area;
    (void)data;
    (void)bpp;
}

bool xiaotai_ui_host_preview(uint8_t display, uint16_t *width, uint16_t *height, const uint8_t **rgb888)
{
    (void)display;
    (void)width;
    (void)height;
    (void)rgb888;
    return false;
}
#endif

static xiaotai_ui_surface_rect_t native_area(const xiaotai_ui_surface_t *desc, xiaotai_ui_surface_rect_t a)
{
    switch (desc->rotation) {
        case 1: return (xiaotai_ui_surface_rect_t){(uint16_t)(desc->height - a.y - a.height), a.x, a.height, a.width};
        case 2: return (xiaotai_ui_surface_rect_t){(uint16_t)(desc->width - a.x - a.width),
                                                   (uint16_t)(desc->height - a.y - a.height), a.width, a.height};
        case 3: return (xiaotai_ui_surface_rect_t){a.y, (uint16_t)(desc->width - a.x - a.width), a.height, a.width};
        default: return a;
    }
}

static void flush_cb(lv_display_t *root, const lv_area_t *lv_area, uint8_t *data)
{
    ui_display_t *display = lv_display_get_user_data(root);
    const xiaotai_ui_surface_t *desc = &display->surface;
    const uint16_t width = (uint16_t)lv_area_get_width(lv_area);
    const uint16_t height = (uint16_t)lv_area_get_height(lv_area);
    const uint8_t bpp = desc->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565 ? 2U : 3U;
    if (lv_area->x1 >= 0 && lv_area->y1 >= 0 && lv_area->x2 < desc->width &&
        lv_area->y2 < desc->height && width && height) {
        preview_store(display, lv_area, data, bpp);
    }
    if (lv_area->x1 >= 0 && lv_area->y1 >= 0 && lv_area->x2 < desc->width &&
        lv_area->y2 < desc->height && width && height &&
        !ui_lvgl_capture_flush(display, lv_area, data, (size_t)width * bpp)) {
        xiaotai_ui_surface_rect_t area = {.x = (uint16_t)lv_area->x1, .y = (uint16_t)lv_area->y1,
                                          .width = width, .height = height};
        const uint32_t pixels = (uint32_t)width * height;
        uint8_t *out = data;
        if (desc->rotation) {
            out = lv_display_get_driver_data(root);
            area = native_area(desc, area);
            for (size_t y = 0; y < height; ++y) {
                for (size_t x = 0; x < width; ++x) {
                    const size_t at = desc->rotation == 2U ? (size_t)pixels - 1U - (y * width + x)
                        : desc->rotation == 1U ? x * height + (height - 1U - y) : (width - 1U - x) * height + y;
                    memcpy(out + at * bpp, data + (y * width + x) * bpp, bpp);
                }
            }
        }
        const bool swap = bpp == 2U && (desc->flags & XIAOTAI_UI_SURFACE_SWAP_BYTES) != 0U;
        if (swap) lv_draw_sw_rgb565_swap(out, pixels);
        const xiaotai_ui_surface_buffer_t src = {
            .pixels = out,
            .stride_bytes = (uint32_t)area.width * bpp,
            .size_bytes = pixels * bpp,
            .width = area.width,
            .height = area.height,
            .pixel_format = desc->pixel_format,
        };
        const int64_t start_us = xiaotai_time_us();
        const xiaotai_err_t err = ui_surface_status_to_err(desc->ops.present(desc->ctx, &area, &src));
        const int64_t elapsed_us = xiaotai_time_us() - start_us;
        if (swap) lv_draw_sw_rgb565_swap(out, pixels);
        ui_count_flush(display, pixels, (size_t)pixels * bpp, elapsed_us > 0 ? (uint64_t)elapsed_us : 0U);
        if (err != XIAOTAI_OK) {
            (void)xiaotai_mutex_lock(&g_ui.lock, XIAOTAI_WAIT_FOREVER);
            ++display->frame.errors;
            xiaotai_mutex_unlock(&g_ui.lock);
        }
    }
    lv_display_flush_ready(root);
}

bool ui_lvgl_port_push(ui_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    const xiaotai_ui_surface_t *desc = &display->surface;
    const xiaotai_ui_surface_rect_t rect = {.x = (uint16_t)area->x1, .y = (uint16_t)area->y1,
        .width = (uint16_t)lv_area_get_width(area), .height = (uint16_t)lv_area_get_height(area)};
    const uint32_t count = (uint32_t)rect.width * rect.height;
    const bool swap = (desc->flags & XIAOTAI_UI_SURFACE_SWAP_BYTES) != 0U;
    if (swap) lv_draw_sw_rgb565_swap(pixels, count);
    preview_store(display, area, pixels, 2U);
    if (swap) lv_draw_sw_rgb565_swap(pixels, count);
    const xiaotai_ui_surface_buffer_t src = {
        .pixels = pixels,
        .stride_bytes = (uint32_t)rect.width * 2U,
        .size_bytes = count * 2U,
        .width = rect.width,
        .height = rect.height,
        .pixel_format = desc->pixel_format,
    };
    const xiaotai_err_t err = ui_surface_status_to_err(desc->ops.present(desc->ctx, &rect, &src));
    ui_count_flush(display, count, (size_t)count * 2U, 0U);
    return err == XIAOTAI_OK;
}

xiaotai_err_t ui_lvgl_port_open(ui_display_t *display, lv_display_t **out)
{
    *out = NULL;
    const xiaotai_ui_surface_t *desc = &display->surface;
    if (desc->rotation > 3U || (desc->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565 &&
                                desc->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB888)) {
        return XIAOTAI_ERR_NOT_SUPPORTED;
    }
    const uint32_t bpp = desc->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_RGB565 ? 2U : 3U;
    uint32_t rows = desc->height;
    const bool partial = desc->mode == XIAOTAI_UI_SURFACE_PARTIAL;
    if (partial) {
        const uint32_t limit = desc->strip_rows ? desc->strip_rows : PORT_STRIP_ROWS;
        if (rows > limit) rows = limit;
    }
    const uint64_t bytes = (uint64_t)desc->width * rows * bpp;
    if (!bytes || bytes > UINT32_MAX || bytes > SIZE_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    const size_t alignment = LV_DRAW_BUF_ALIGN > sizeof(void *) ? LV_DRAW_BUF_ALIGN : sizeof(void *);
    const xiaotai_mem_kind_t kind = (desc->flags & XIAOTAI_UI_SURFACE_DMA_BUFFER) != 0U
        ? XIAOTAI_MEM_DMA : XIAOTAI_MEM_BULK;
    void *pixels = ui_alloc_aligned(kind, alignment, (size_t)bytes);
    if (!pixels) return XIAOTAI_ERR_NO_MEM;
    void *rotated = desc->rotation ? ui_alloc_aligned(kind, alignment, (size_t)bytes) : NULL;
    lv_display_t *root = desc->rotation && !rotated ? NULL : lv_display_create(desc->width, desc->height);
    if (!root) {
        ui_free_aligned(rotated);
        ui_free_aligned(pixels);
        return XIAOTAI_ERR_NO_MEM;
    }
    lv_display_set_driver_data(root, rotated);
    lv_display_set_color_format(root, bpp == 2U ? LV_COLOR_FORMAT_RGB565 : LV_COLOR_FORMAT_RGB888);
    lv_display_set_buffers(root, pixels, NULL, (uint32_t)bytes,
                           partial ? LV_DISPLAY_RENDER_MODE_PARTIAL : LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_user_data(root, display);
    lv_display_set_flush_cb(root, flush_cb);
    lv_timer_pause(lv_display_get_refr_timer(root));
    *out = root;
    return XIAOTAI_OK;
}

void ui_lvgl_port_close(ui_display_t *display, lv_display_t *root)
{
    void *pixels = lv_display_get_buf_active(root)->data;
    void *rotated = lv_display_get_driver_data(root);
    lv_display_delete(root);
    ui_free_aligned(rotated);
    ui_free_aligned(pixels);
#if XIAOTAI_UI_HOST_PREVIEW
    const uint8_t index = display->host.index;
    if (index < HOST_PREVIEW_DISPLAYS) {
        xiaotai_mem_free(s_preview[index].rgb);
        s_preview[index].rgb = NULL;
    }
#else
    (void)display;
#endif
}

bool ui_lvgl_port_ready(lv_display_t *root)
{
    (void)root;
    return true;
}

void ui_lvgl_port_settle(lv_display_t *root)
{
    ui_display_t *display = lv_display_get_user_data(root);
    if (display && display->surface.ops.flush) {
        (void)display->surface.ops.flush(display->surface.ctx, 1000U);
    }
}

void ui_lvgl_port_reset(void) {}

void ui_lvgl_port_report(char *words, size_t capacity)
{
    if (words && capacity) words[0] = '\0';
}

void ui_lvgl_port_memory(char *words, size_t capacity)
{
    if (words && capacity) words[0] = '\0';
}

xiaotai_err_t ui_lvgl_port_accelerate(bool on)
{
    (void)on;
    return XIAOTAI_ERR_NOT_SUPPORTED;
}
