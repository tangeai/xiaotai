// SPDX-License-Identifier: MIT
/* Portable LVGL 9.5.0 surface adapter consuming ONLY xiaotai/ui_surface.h.
 * No HAL, video, MIPI-DSI, PPA, or chip SDK dependencies. */
#include "lvgl/ui_lvgl_private.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

#include <stdatomic.h>
#include <string.h>

enum { PORT_STRIP_ROWS = 16, HOST_PREVIEW_DISPLAYS = 2 };

#ifndef XIAOTAI_UI_HOST_PREVIEW
#define XIAOTAI_UI_HOST_PREVIEW 1
#endif

#if XIAOTAI_UI_HOST_PREVIEW
/* Leaf mutex in static internal RAM; never acquires g_ui.lock or lvgl_lock
 * while held so lock ordering cannot invert. */
static xiaotai_mutex_t s_preview_lock;
static atomic_int s_preview_lock_state; /* 0: uninit, 1: initing, 2: ready */

static struct {
    uint16_t width, height;
    uint8_t *rgb;
} s_preview[HOST_PREVIEW_DISPLAYS];

static bool preview_lock(void)
{
    int state = atomic_load_explicit(&s_preview_lock_state, memory_order_acquire);
    while (state != 2) {
        if (state == 0) {
            int expected = 0;
            if (atomic_compare_exchange_strong_explicit(&s_preview_lock_state, &expected, 1,
                                                        memory_order_acq_rel, memory_order_acquire)) {
                if (xiaotai_mutex_init(&s_preview_lock) != XIAOTAI_OK) {
                    atomic_store_explicit(&s_preview_lock_state, 0, memory_order_release);
                    return false;
                }
                atomic_store_explicit(&s_preview_lock_state, 2, memory_order_release);
                break;
            }
        }
        state = atomic_load_explicit(&s_preview_lock_state, memory_order_acquire);
    }
    return xiaotai_mutex_lock(&s_preview_lock, XIAOTAI_WAIT_FOREVER);
}

static void preview_unlock(void) { xiaotai_mutex_unlock(&s_preview_lock); }

static void preview_store(const ui_display_t *display, const lv_area_t *area, const uint8_t *data, uint8_t bpp)
{
    const uint8_t index = display->host.index;
    const xiaotai_ui_surface_t *desc = &display->surface;
    if (index >= HOST_PREVIEW_DISPLAYS || !preview_lock()) return;
    if (!s_preview[index].rgb || s_preview[index].width != desc->width || s_preview[index].height != desc->height) {
        uint8_t *fresh = xiaotai_mem_calloc(XIAOTAI_MEM_BULK, (size_t)desc->width * desc->height, 3U);
        if (!fresh) {
            preview_unlock();
            return;
        }
        xiaotai_mem_free(s_preview[index].rgb);
        s_preview[index].rgb = fresh;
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
    preview_unlock();
}

bool xiaotai_ui_host_preview(uint8_t display, uint16_t *width, uint16_t *height,
                             uint8_t *out_rgb888, size_t capacity)
{
    if (display >= HOST_PREVIEW_DISPLAYS || !width || !height) return false;
    if (atomic_load_explicit(&s_preview_lock_state, memory_order_acquire) != 2) return false;
    if (!preview_lock()) return false;
    bool ok = false;
    if (s_preview[display].rgb && s_preview[display].width && s_preview[display].height) {
        const size_t need = (size_t)s_preview[display].width * s_preview[display].height * 3U;
        *width = s_preview[display].width;
        *height = s_preview[display].height;
        if (!out_rgb888) {
            ok = true;
        } else if (capacity >= need) {
            memcpy(out_rgb888, s_preview[display].rgb, need);
            ok = true;
        }
    }
    preview_unlock();
    return ok;
}
#else
static void preview_store(const ui_display_t *display, const lv_area_t *area, const uint8_t *data, uint8_t bpp)
{
    (void)display;
    (void)area;
    (void)data;
    (void)bpp;
}

bool xiaotai_ui_host_preview(uint8_t display, uint16_t *width, uint16_t *height,
                             uint8_t *out_rgb888, size_t capacity)
{
    (void)display;
    (void)width;
    (void)height;
    (void)out_rgb888;
    (void)capacity;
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

static lv_color_format_t color_format(uint8_t pixel)
{
    switch (pixel) {
        case XIAOTAI_UI_SURFACE_PIXEL_RGB565: return LV_COLOR_FORMAT_RGB565;
        case XIAOTAI_UI_SURFACE_PIXEL_RGB888: return LV_COLOR_FORMAT_RGB888;
        case XIAOTAI_UI_SURFACE_PIXEL_XRGB8888: return LV_COLOR_FORMAT_XRGB8888;
        default: return LV_COLOR_FORMAT_UNKNOWN;
    }
}

/* LVGL sizes partial refreshes by bytes. A narrow dirty area (or a
 * rotated one) can span more native rows than the display accepts. */
static xiaotai_err_t present_buffer(const xiaotai_ui_surface_t *desc, xiaotai_ui_surface_rect_t area,
                                    xiaotai_ui_surface_buffer_t src)
{
    uint16_t remaining = area.height;
    const uint16_t limit = desc->mode == XIAOTAI_UI_SURFACE_PARTIAL && desc->strip_rows
                               ? desc->strip_rows : remaining;
    while (remaining) {
        area.height = src.height = remaining > limit ? limit : remaining;
        src.size_bytes = src.stride_bytes * src.height;
        const int status = desc->ops.present(desc->ctx, &area, &src);
        if (status != XIAOTAI_UI_SURFACE_OK) return ui_surface_status_to_err(status);
        remaining -= area.height;
        area.y += area.height;
        src.pixels = (uint8_t *)src.pixels + src.size_bytes;
    }
    return XIAOTAI_OK;
}

static void flush_cb(lv_display_t *root, const lv_area_t *lv_area, uint8_t *data)
{
    ui_display_t *display = lv_display_get_user_data(root);
    const xiaotai_ui_surface_t *desc = &display->surface;
    const uint16_t width = (uint16_t)lv_area_get_width(lv_area);
    const uint16_t height = (uint16_t)lv_area_get_height(lv_area);
    const uint8_t bpp = lv_color_format_get_size(lv_display_get_color_format(root));
    /* Keep preview, capture, swap and transport on the same packed rows
     * even with a larger LV_DRAW_BUF_STRIDE_ALIGN on the target. */
    const uint32_t row = (uint32_t)width * bpp;
    const uint32_t stride = lv_display_get_buf_active(root)->header.stride;
    if (stride > row) {
        for (uint16_t y = 1; y < height; ++y)
            memmove(data + (size_t)y * row, data + (size_t)y * stride, row);
    }
    if (lv_area->x1 >= 0 && lv_area->y1 >= 0 && lv_area->x2 < desc->width &&
        lv_area->y2 < desc->height && width && height) {
        preview_store(display, lv_area, data, bpp);
    }
    if (lv_area->x1 >= 0 && lv_area->y1 >= 0 && lv_area->x2 < desc->width &&
        lv_area->y2 < desc->height && width && height &&
        !ui_lvgl_capture_flush(display, lv_area, data, (size_t)width * bpp) &&
        !ui_lvgl_defer_if_busy(display, lv_area, false)) {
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
        const xiaotai_err_t err = present_buffer(desc, area, src);
        const int64_t elapsed_us = xiaotai_time_us() - start_us;
        if (swap) lv_draw_sw_rgb565_swap(out, pixels);
        ui_count_flush(display, pixels, (size_t)pixels * bpp, elapsed_us > 0 ? (uint64_t)elapsed_us : 0U);
        if (err == XIAOTAI_ERR_BUSY) {
            (void)ui_lvgl_defer_if_busy(display, lv_area, true);
        } else if (err != XIAOTAI_OK) {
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
    if (ui_lvgl_defer_if_busy(display, area, false)) return false;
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
    const xiaotai_err_t err = present_buffer(desc, rect, src);
    if (err == XIAOTAI_ERR_BUSY) (void)ui_lvgl_defer_if_busy(display, area, true);
    ui_count_flush(display, count, (size_t)count * 2U, 0U);
    return err == XIAOTAI_OK;
}

/* LVGL's default REFR_REQUEST listener resumes this timer on every
 * invalidation. Run after it so the global handler never flushes a panel. */
static void keep_manual(lv_event_t *event)
{
    lv_timer_pause(lv_event_get_user_data(event));
}

xiaotai_err_t ui_lvgl_port_open(ui_display_t *display, lv_display_t **out)
{
    *out = NULL;
    const xiaotai_ui_surface_t *desc = &display->surface;
    const lv_color_format_t cf = color_format(desc->pixel_format);
    if (desc->rotation > 3U || cf == LV_COLOR_FORMAT_UNKNOWN) return XIAOTAI_ERR_NOT_SUPPORTED;
    const uint32_t bpp = lv_color_format_get_size(cf);
    /* Dirty rectangles and rotation below require tightly packed source rows. */
    if (cf == LV_COLOR_FORMAT_XRGB8888 && lv_draw_buf_width_to_stride(1, cf) != bpp)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    uint32_t rows = desc->height;
    const bool partial = desc->mode == XIAOTAI_UI_SURFACE_PARTIAL;
    if (partial) {
        const uint32_t limit = desc->strip_rows ? desc->strip_rows : PORT_STRIP_ROWS;
        if (rows > limit) rows = limit;
    }
    const uint64_t bytes = (uint64_t)lv_draw_buf_width_to_stride(desc->width, cf) * rows;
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
    lv_display_set_color_format(root, cf);
    lv_display_set_buffers(root, pixels, NULL, (uint32_t)bytes,
                           partial ? LV_DISPLAY_RENDER_MODE_PARTIAL : LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_user_data(root, display);
    lv_display_set_flush_cb(root, flush_cb);
    lv_timer_t *timer = lv_display_get_refr_timer(root);
    lv_timer_pause(timer);
    /* LVGL 9.5's display callback registration returns void. */
    const uint32_t before = lv_display_get_event_count(root);
    lv_display_add_event_cb(root, keep_manual, LV_EVENT_REFR_REQUEST, timer);
    if (lv_display_get_event_count(root) == before) {
        ui_lvgl_port_close(display, root);
        return XIAOTAI_ERR_NO_MEM;
    }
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
    if (index < HOST_PREVIEW_DISPLAYS &&
        atomic_load_explicit(&s_preview_lock_state, memory_order_acquire) == 2 &&
        preview_lock()) {
        uint8_t *old = s_preview[index].rgb;
        s_preview[index].rgb = NULL;
        s_preview[index].width = 0U;
        s_preview[index].height = 0U;
        preview_unlock();
        xiaotai_mem_free(old);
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
