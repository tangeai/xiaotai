// SPDX-License-Identifier: MIT
/* Portable LVGL 9.5.0 surface adapter consuming ONLY xiaotai/ui_surface.h.
 * No HAL, video, MIPI-DSI, PPA, or chip SDK dependencies. */
#include "lvgl/ui_lvgl_private.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/sys.h"

#include <stdatomic.h>
#include <string.h>

enum { PORT_STRIP_ROWS = 16, HOST_PREVIEW_DISPLAYS = 2, PRESENT_TASK_STACK_BYTES = 4096 };
enum { MAX_REDRAWS = 2 };

typedef struct {
    void *buf1;
    void *buf2;
    void *rotated;
    uint8_t redraws;
    bool failed, presented, deferred, rendering;
#if XIAOTAI_UI_PRESENT_TASK
    bool async_active;
    bool in_flight;
    atomic_bool stop;
    xiaotai_task_t task;
    xiaotai_signal_t kick;
    xiaotai_signal_t done;
    xiaotai_signal_t exited;
    ui_display_t *job_display;
    lv_area_t job_lv_area;
    xiaotai_ui_surface_rect_t job_area;
    xiaotai_ui_surface_buffer_t job_src;
    uint32_t job_pixels;
    bool job_swap;
    xiaotai_err_t job_err;
    unsigned kick_ms, last_warning_ms;
    atomic_uint worker_start_ms, present_done_ms, stats_done_ms;
#endif
} port_display_state_t;

#ifndef XIAOTAI_UI_HOST_PREVIEW
#define XIAOTAI_UI_HOST_PREVIEW 1
#endif

#if XIAOTAI_UI_HOST_PREVIEW
/* Leaf mutex in static internal RAM; never acquires g_ui.lock or lvgl_lock
 * while held so lock ordering cannot invert. */
static xiaotai_mutex_t s_preview_lock;
static atomic_int s_preview_lock_state; /* 0: uninit, 1: initing, 2: ready */

typedef struct {
    uint16_t width, height;
    uint8_t *pending, *rgb;
    bool dirty, interrupted;
} preview_t;

static preview_t s_preview[HOST_PREVIEW_DISPLAYS];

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

/* Only the LVGL owner writes pending. Keep accepted strips across BUSY:
 * the next refresh may redraw just the missing tail. */
static void preview_store(const ui_display_t *display, const lv_area_t *area, const uint8_t *data,
                          uint8_t bpp, bool swapped, xiaotai_err_t result)
{
    const uint8_t index = display->host.index;
    const xiaotai_ui_surface_t *desc = &display->surface;
    if (index >= HOST_PREVIEW_DISPLAYS) return;
    preview_t *p = &s_preview[index];
    if (result != XIAOTAI_OK) {
        p->interrupted = true;
        return;
    }
    if (!p->pending) return;
    p->dirty = true;
    const int32_t width = lv_area_get_width(area);
    for (int32_t y = area->y1; y <= area->y2; ++y) {
        const uint8_t *src = data + (size_t)(y - area->y1) * (size_t)width * bpp;
        uint8_t *dst = p->pending + ((size_t)y * desc->width + (size_t)area->x1) * 3U;
        for (int32_t x = 0; x < width; ++x, src += bpp, dst += 3) {
            if (bpp == 2U) {
                const uint16_t px = (uint16_t)(src[swapped] | (src[!swapped] << 8));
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

static void preview_publish(const ui_display_t *display, bool settled)
{
    const uint8_t index = display->host.index;
    if (index >= HOST_PREVIEW_DISPLAYS) return;
    preview_t *p = &s_preview[index];
    /* A missed strip needs a redraw. A pending fence alone can settle
     * on a later step without drawing anything else. */
    if (p->interrupted) {
        p->dirty = p->interrupted = false;
        return;
    }
    if (!settled || !p->dirty || !preview_lock()) return;
    p->dirty = false;
    p->width = display->surface.width;
    p->height = display->surface.height;
    const size_t bytes = (size_t)p->width * p->height * 3U;
    p->rgb = p->pending + bytes;
    memcpy(p->rgb, p->pending, bytes);
    preview_unlock();
}

bool xiaotai_ui_host_preview(uint8_t display, uint16_t *width, uint16_t *height,
                             uint8_t *out_rgb888, size_t capacity)
{
    if (display >= HOST_PREVIEW_DISPLAYS || !width || !height) return false;
    if (atomic_load_explicit(&s_preview_lock_state, memory_order_acquire) != 2) return false;
    if (!ui_access_begin()) return false;
    if (!preview_lock()) {
        ui_access_end();
        return false;
    }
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
    ui_access_end();
    return ok;
}
#else
static void preview_store(const ui_display_t *display, const lv_area_t *area, const uint8_t *data,
                          uint8_t bpp, bool swapped, xiaotai_err_t result)
{
    (void)display;
    (void)area;
    (void)data;
    (void)bpp;
    (void)swapped;
    (void)result;
}

static void preview_publish(const ui_display_t *display, bool settled) { (void)display; (void)settled; }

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

int ui_lvgl_present_strip(const xiaotai_ui_surface_t *d, const xiaotai_ui_surface_rect_t *r,
                          const xiaotai_ui_surface_buffer_t *src)
{
    if (!d || !d->ops.present || !r || !src || !src->pixels || !r->width || !r->height ||
        src->reserved[0] || src->reserved[1] || src->reserved[2] ||
        r->width != src->width || r->height != src->height || src->pixel_format != d->pixel_format ||
        (d->strip_rows && r->height > d->strip_rows)) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    const bool sideways = (d->rotation & 1U) != 0;
    if (r->x + r->width > (sideways ? d->height : d->width) ||
        r->y + r->height > (sideways ? d->width : d->height)) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    const bool native = d->pixel_format == XIAOTAI_UI_SURFACE_PIXEL_XRGB8888;
    if (native ? (d->flags & XIAOTAI_UI_SURFACE_SWAP_BYTES) != 0 :
                 d->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    const unsigned bytes = native ? 4U : 2U;
    const uint32_t packed = r->width * bytes;
    const uint32_t stride = src->stride_bytes ? src->stride_bytes : packed;
    if ((uintptr_t)src->pixels % bytes || stride % bytes || stride < packed || (!native && stride != packed) ||
        (uint64_t)stride * r->height > src->size_bytes) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    if (stride == packed) return d->ops.present(d->ctx, r, src);

    xiaotai_ui_surface_rect_t line = *r;
    xiaotai_ui_surface_buffer_t row = *src;
    line.height = row.height = 1;
    row.stride_bytes = row.size_bytes = packed;
    for (unsigned i = 0; i < r->height; ++i) {
        line.y = r->y + i;
        row.pixels = (uint8_t *)src->pixels + (size_t)i * stride;
        const int status = d->ops.present(d->ctx, &line, &row);
        if (status) return status;
    }
    return XIAOTAI_UI_SURFACE_OK;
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
        const bool live = desc->mode == XIAOTAI_UI_SURFACE_PARTIAL && !desc->ops.flush &&
                          desc->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB888;
        const int status = live ? ui_lvgl_present_strip(desc, &area, &src)
                                : desc->ops.present(desc->ctx, &area, &src);
        if (status != XIAOTAI_UI_SURFACE_OK) return ui_surface_status_to_err(status);
        remaining -= area.height;
        area.y += area.height;
        src.pixels = (uint8_t *)src.pixels + src.size_bytes;
    }
    return XIAOTAI_OK;
}

static void count_error(ui_display_t *display)
{
    (void)xiaotai_mutex_lock(&g_ui.lock, XIAOTAI_WAIT_FOREVER);
    ++display->frame.errors;
    xiaotai_mutex_unlock(&g_ui.lock);
}

/* Only the LVGL owner queues redraws. Charge the budget at settle, not
 * per strip: a successful prefix must not mask a repeatedly failing tail. */
static void present_result(ui_display_t *display, port_display_state_t *st,
                           const lv_area_t *area, xiaotai_err_t err)
{
    if (err == XIAOTAI_OK) {
        if (st) st->presented = true;
        return;
    }
    if (err == XIAOTAI_ERR_BUSY) {
        if (st) st->deferred = true;
    } else {
        count_error(display);
        if (!st || !display->lvgl || (err != XIAOTAI_ERR_TIMEOUT && err != XIAOTAI_FAIL)) return;
        st->failed = true;
        if (st->redraws >= MAX_REDRAWS) return;
    }
    (void)ui_lvgl_defer_if_busy(display, area, true);
}

static bool skip_strip(ui_display_t *display, const port_display_state_t *st, const lv_area_t *area)
{
    /* Join skipped areas to a pending redraw, but never start one on the last attempt. */
    return ui_lvgl_defer_if_busy(display, area, false) || (st && st->failed);
}

#if XIAOTAI_UI_PRESENT_TASK
/* Zero means the worker has not reached this point in the current strip. */
static unsigned flush_ms(void)
{
    const unsigned ms = (unsigned)(xiaotai_time_us() / 1000);
    return ms ? ms : 1U;
}

static void report_flush(const port_display_state_t *st, unsigned done)
{
    const unsigned stats = atomic_load(&st->stats_done_ms);
    const unsigned presented = atomic_load(&st->present_done_ms);
    const unsigned started = atomic_load(&st->worker_start_ms);
    const char *stage = done ? "done" : stats ? "signal" : presented ? "stats" : started ? "present" : "worker";
    XIAOTAI_LOGW("ui", "flush display=%u stage=%s kick=%u worker_start=%u present_done=%u stats_done=%u done=%u ms",
                 (unsigned)st->job_display->host.index, stage, st->kick_ms, started, presented, stats, done);
}

static void present_worker(void *arg)
{
    port_display_state_t *st = arg;
    for (;;) {
        (void)xiaotai_signal_take(&st->kick, XIAOTAI_WAIT_FOREVER);
        if (atomic_load_explicit(&st->stop, memory_order_acquire)) break;
        atomic_store(&st->worker_start_ms, flush_ms());
        ui_display_t *display = st->job_display;
        const xiaotai_ui_surface_t *desc = &display->surface;
        uint8_t *out = st->job_src.pixels;
        if (st->job_swap) lv_draw_sw_rgb565_swap(out, st->job_pixels);
        const int64_t start_us = xiaotai_time_us();
        const xiaotai_err_t err = present_buffer(desc, st->job_area, st->job_src);
        const int64_t elapsed_us = xiaotai_time_us() - start_us;
        atomic_store(&st->present_done_ms, flush_ms());
        if (st->job_swap) lv_draw_sw_rgb565_swap(out, st->job_pixels);
        ui_count_flush(display, st->job_pixels, (size_t)st->job_pixels * 2U,
                       elapsed_us > 0 ? (uint64_t)elapsed_us : 0U);
        atomic_store(&st->stats_done_ms, flush_ms());
        st->job_err = err;
        xiaotai_signal_give(&st->done);
    }
    xiaotai_signal_give(&st->exited);
    xiaotai_task_exit();
}

static void finish_strip(lv_display_t *root, port_display_state_t *st)
{
    st->in_flight = false;
    /* Async is unrotated RGB565. The worker has restored byte order. */
    preview_store(st->job_display, &st->job_lv_area, st->job_src.pixels, 2U, false, st->job_err);
    present_result(st->job_display, st, &st->job_lv_area, st->job_err);
    lv_display_flush_ready(root);
}

static void wait_inflight(lv_display_t *root, port_display_state_t *st)
{
    if (!st || !st->async_active || !st->in_flight) return;
    /* Only the real completion transfers ownership of the strip back.
     * Limit warnings across successive slow strips on this display. */
    bool reported = false;
    while (!xiaotai_signal_take(&st->done, 250)) {
        const unsigned now = flush_ms();
        if (st->last_warning_ms && now - st->last_warning_ms < 2000U) continue;
        st->last_warning_ms = now;
        report_flush(st, 0);
        reported = true;
    }
    if (reported) report_flush(st, flush_ms());
    finish_strip(root, st);
}

static void flush_wait_cb(lv_display_t *root)
{
    port_display_state_t *st = lv_display_get_driver_data(root);
    wait_inflight(root, st);
}
#endif

static void flush_cb(lv_display_t *root, const lv_area_t *lv_area, uint8_t *data)
{
    ui_display_t *display = lv_display_get_user_data(root);
    port_display_state_t *st = lv_display_get_driver_data(root);
    const xiaotai_ui_surface_t *desc = &display->surface;
    const uint16_t width = (uint16_t)lv_area_get_width(lv_area);
    const uint16_t height = (uint16_t)lv_area_get_height(lv_area);
    const uint8_t bpp = lv_color_format_get_size(lv_display_get_color_format(root));
    /* Keep preview, capture, swap and transport on the same packed rows
     * even with a larger LV_DRAW_BUF_STRIDE_ALIGN on the target. */
    const uint32_t row = (uint32_t)width * bpp;
    const lv_draw_buf_t *active = lv_display_get_buf_active(root);
    const uint32_t stride = active ? active->header.stride : 0;
    if (lv_area->x1 < 0 || lv_area->y1 < 0 || lv_area->x2 >= desc->width || lv_area->y2 >= desc->height ||
        lv_area->x2 < lv_area->x1 || lv_area->y2 < lv_area->y1 ||
        !active || !data || !bpp || stride < row || (uint64_t)stride * height > active->data_size ||
        (bpp != 3U && ((uintptr_t)data % bpp || stride % bpp))) {
        count_error(display);
        lv_display_flush_ready(root);
        return;
    }
    if (stride > row) {
        for (uint16_t y = 1; y < height; ++y)
            memmove(data + (size_t)y * row, data + (size_t)y * stride, row);
    }
    if (!ui_lvgl_capture_flush(display, lv_area, data, (size_t)width * bpp) &&
        !skip_strip(display, st, lv_area)) {
        xiaotai_ui_surface_rect_t area = {.x = (uint16_t)lv_area->x1, .y = (uint16_t)lv_area->y1,
                                          .width = width, .height = height};
        const uint32_t pixels = (uint32_t)width * height;
        uint8_t *out = data;
        if (desc->rotation) {
            out = st->rotated;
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
        const xiaotai_ui_surface_buffer_t src = {
            .pixels = out,
            .stride_bytes = (uint32_t)area.width * bpp,
            .size_bytes = pixels * bpp,
            .width = area.width,
            .height = area.height,
            .pixel_format = desc->pixel_format,
        };
#if XIAOTAI_UI_PRESENT_TASK
        if (st && st->async_active) {
            wait_inflight(root, st);
            if (skip_strip(display, st, lv_area)) {
                lv_display_flush_ready(root);
                return;
            }
            st->job_display = display;
            st->job_lv_area = *lv_area;
            st->job_area = area;
            st->job_src = src;
            st->job_pixels = pixels;
            st->job_swap = swap;
            st->job_err = XIAOTAI_OK;
            atomic_store(&st->worker_start_ms, 0);
            atomic_store(&st->present_done_ms, 0);
            atomic_store(&st->stats_done_ms, 0);
            st->kick_ms = flush_ms();
            st->in_flight = true;
            xiaotai_signal_give(&st->kick);
            return;
        }
#endif
        if (swap) lv_draw_sw_rgb565_swap(out, pixels);
        const int64_t start_us = xiaotai_time_us();
        const xiaotai_err_t err = present_buffer(desc, area, src);
        const int64_t elapsed_us = xiaotai_time_us() - start_us;
        if (swap) lv_draw_sw_rgb565_swap(out, pixels);
        preview_store(display, lv_area, data, bpp, false, err);
        /* A standalone synchronous port has no driver step to settle it. */
        if (!display->lvgl && !desc->ops.flush && lv_display_flush_is_last(root)) preview_publish(display, true);
        ui_count_flush(display, pixels, (size_t)pixels * bpp, elapsed_us > 0 ? (uint64_t)elapsed_us : 0U);
        present_result(display, st, lv_area, err);
    }
    lv_display_flush_ready(root);
}

bool ui_lvgl_port_push(ui_display_t *display, const lv_area_t *area, uint8_t *pixels)
{
    const xiaotai_ui_surface_t *desc = &display->surface;
    lv_display_t *root = display->host.root;
    port_display_state_t *st = root ? lv_display_get_driver_data(root) : NULL;
#if XIAOTAI_UI_PRESENT_TASK
    wait_inflight(root, st);
#endif
    if (skip_strip(display, st, area)) return false;
    const xiaotai_ui_surface_rect_t rect = {.x = (uint16_t)area->x1, .y = (uint16_t)area->y1,
        .width = (uint16_t)lv_area_get_width(area), .height = (uint16_t)lv_area_get_height(area)};
    const uint32_t count = (uint32_t)rect.width * rect.height;
    const bool swap = (desc->flags & XIAOTAI_UI_SURFACE_SWAP_BYTES) != 0U;
    const xiaotai_ui_surface_buffer_t src = {
        .pixels = pixels,
        .stride_bytes = (uint32_t)rect.width * 2U,
        .size_bytes = count * 2U,
        .width = rect.width,
        .height = rect.height,
        .pixel_format = desc->pixel_format,
    };
    const xiaotai_err_t err = present_buffer(desc, rect, src);
    preview_store(display, area, pixels, 2U, swap, err);
    present_result(display, st, area, err);
    ui_count_flush(display, count, (size_t)count * 2U, 0U);
    return err == XIAOTAI_OK;
}

/* LVGL's default REFR_REQUEST listener resumes this timer on every
 * invalidation. Run after it so the global handler never flushes a panel. */
static void display_event(lv_event_t *event)
{
    lv_display_t *root = lv_event_get_user_data(event);
    port_display_state_t *st = lv_display_get_driver_data(root);
    switch (lv_event_get_code(event)) {
        case LV_EVENT_REFR_REQUEST:
            lv_timer_pause(lv_display_get_refr_timer(root));
            break;
        case LV_EVENT_RENDER_START: st->rendering = true; break;
        case LV_EVENT_RENDER_READY: st->rendering = false; break;
        case LV_EVENT_INVALIDATE_AREA: {
            /* LVGL 9.5 probes the draw height with a one-column area during
             * rendering. Never clip a real invalidation (including column 0).
             * Narrow regions otherwise fit extra rows that present_buffer
             * has to send as a separate short tail on every pass. */
            lv_area_t *a = lv_event_get_param(event);
            if (!st->rendering || !a || a->x1 || a->x2 || a->y1) break;
            const ui_display_t *display = lv_display_get_user_data(root);
            const int32_t rows = display->surface.strip_rows;
            if (a->y2 >= rows) a->y2 = rows - 1;
            break;
        }
        default: break;
    }
}

xiaotai_err_t ui_lvgl_port_open(ui_display_t *display, lv_display_t **out)
{
    *out = NULL;
    const xiaotai_ui_surface_t *desc = &display->surface;
    const lv_color_format_t cf = color_format(desc->pixel_format);
    if (desc->rotation > 3U || cf == LV_COLOR_FORMAT_UNKNOWN) return XIAOTAI_ERR_NOT_SUPPORTED;
    uint32_t rows = desc->height;
    const bool partial = desc->mode == XIAOTAI_UI_SURFACE_PARTIAL;
    if (partial) {
        const uint32_t limit = desc->strip_rows ? desc->strip_rows : PORT_STRIP_ROWS;
        if (rows > limit) rows = limit;
    }
    uint64_t bytes = (uint64_t)lv_draw_buf_width_to_stride(desc->width, cf) * rows;
    if (!bytes || bytes > UINT32_MAX || bytes > SIZE_MAX) return XIAOTAI_ERR_INVALID_SIZE;
    const size_t alignment = LV_DRAW_BUF_ALIGN > sizeof(void *) ? LV_DRAW_BUF_ALIGN : sizeof(void *);
    const xiaotai_mem_kind_t kind = (desc->flags & XIAOTAI_UI_SURFACE_DMA_BUFFER) != 0U
        ? XIAOTAI_MEM_DMA : XIAOTAI_MEM_BULK;
    port_display_state_t *st = xiaotai_mem_calloc(XIAOTAI_MEM_INTERNAL, 1U, sizeof(*st));
    if (!st) return XIAOTAI_ERR_NO_MEM;
    /* Draw five strips per pass on the small landscape surface. present_buffer
     * still splits at the six-row transport limit; never grow a DMA buffer. */
    if (partial && !desc->rotation && desc->width == 320 && desc->height == 240 &&
        rows == 6 && cf == LV_COLOR_FORMAT_RGB565 && kind == XIAOTAI_MEM_BULK &&
        xiaotai_mem_has_external() && bytes <= UINT32_MAX / 5U && bytes <= SIZE_MAX / 5U) {
        st->buf1 = ui_alloc_aligned(kind, alignment, (size_t)bytes * 5U);
        if (st->buf1) bytes *= 5U;
    }
    if (!st->buf1) st->buf1 = ui_alloc_aligned(kind, alignment, (size_t)bytes);
    if (!st->buf1) {
        xiaotai_mem_free(st);
        return XIAOTAI_ERR_NO_MEM;
    }
    st->rotated = desc->rotation ? ui_alloc_aligned(kind, alignment, (size_t)bytes) : NULL;
    if (desc->rotation && !st->rotated) {
        ui_free_aligned(st->buf1);
        xiaotai_mem_free(st);
        return XIAOTAI_ERR_NO_MEM;
    }
#if XIAOTAI_UI_PRESENT_TASK
    if (!display->driver.external && partial && !desc->rotation && cf == LV_COLOR_FORMAT_RGB565) {
        st->buf2 = ui_alloc_aligned(kind, alignment, (size_t)bytes);
        if (st->buf2) {
            const bool kick_ok = xiaotai_signal_init(&st->kick) == XIAOTAI_OK;
            const bool done_ok = kick_ok && xiaotai_signal_init(&st->done) == XIAOTAI_OK;
            const bool exited_ok = done_ok && xiaotai_signal_init(&st->exited) == XIAOTAI_OK;
            if (exited_ok) {
                atomic_store_explicit(&st->stop, false, memory_order_relaxed);
                const xiaotai_task_config_t cfg = {
                    .name = "xt_ui_flush",
                    .entry = present_worker,
                    .arg = st,
                    .stack_bytes = PRESENT_TASK_STACK_BYTES,
                    .stack = XIAOTAI_MEM_INTERNAL,
                    .priority = XIAOTAI_UI_TASK_PRIORITY,
                    /* Honor explicit UI affinity. Otherwise pin before floating-point work
                     * can implicitly bind the worker to the camera core. */
                    .core = XIAOTAI_UI_TASK_CORE >= 0 ? XIAOTAI_UI_TASK_CORE : 0,
                };
                if (xiaotai_task_create(&cfg, &st->task) == XIAOTAI_OK) {
                    st->async_active = true;
                }
            }
            if (!st->async_active) {
                if (exited_ok) xiaotai_signal_deinit(&st->exited);
                if (done_ok) xiaotai_signal_deinit(&st->done);
                if (kick_ok) xiaotai_signal_deinit(&st->kick);
                ui_free_aligned(st->buf2);
                st->buf2 = NULL;
            }
        }
    }
#endif
    lv_display_t *root = lv_display_create(desc->width, desc->height);
    if (!root) {
#if XIAOTAI_UI_PRESENT_TASK
        if (st->async_active) {
            atomic_store_explicit(&st->stop, true, memory_order_release);
            xiaotai_signal_give(&st->kick);
            (void)xiaotai_signal_take(&st->exited, XIAOTAI_WAIT_FOREVER);
            xiaotai_signal_deinit(&st->exited);
            xiaotai_signal_deinit(&st->done);
            xiaotai_signal_deinit(&st->kick);
        }
#endif
        ui_free_aligned(st->rotated);
        ui_free_aligned(st->buf2);
        ui_free_aligned(st->buf1);
        xiaotai_mem_free(st);
        return XIAOTAI_ERR_NO_MEM;
    }
    lv_display_set_driver_data(root, st);
    lv_display_set_color_format(root, cf);
    lv_display_set_buffers(root, st->buf1, st->buf2, (uint32_t)bytes,
                           partial ? LV_DISPLAY_RENDER_MODE_PARTIAL : LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_user_data(root, display);
    lv_display_set_flush_cb(root, flush_cb);
#if XIAOTAI_UI_PRESENT_TASK
    if (st->async_active) lv_display_set_flush_wait_cb(root, flush_wait_cb);
#endif
    lv_timer_t *timer = lv_display_get_refr_timer(root);
    lv_timer_pause(timer);
    /* LVGL 9.5's display callback registration returns void. */
    const uint32_t before = lv_display_get_event_count(root);
    /* A quarter-frame transport budget can cover a full refresh in four
     * passes. Keep batching on small-strip panels and native-axis splitting
     * when software rotation swaps rows and columns. */
    const bool quarter = partial && !(desc->rotation & 1U) && desc->height == 4U * desc->strip_rows;
    lv_display_add_event_cb(root, display_event, quarter ? LV_EVENT_ALL : LV_EVENT_REFR_REQUEST, root);
    if (lv_display_get_event_count(root) == before) {
        ui_lvgl_port_close(display, root);
        return XIAOTAI_ERR_NO_MEM;
    }
#if XIAOTAI_UI_HOST_PREVIEW
    /* One allocation for the owner's canvas and the reader's snapshot. */
    if (display->host.index < HOST_PREVIEW_DISPLAYS && preview_lock()) {
        s_preview[display->host.index].pending =
            xiaotai_mem_calloc(XIAOTAI_MEM_BULK, (size_t)desc->width * desc->height, 6U);
        preview_unlock();
    }
#endif
    *out = root;
    return XIAOTAI_OK;
}

void ui_lvgl_port_close(ui_display_t *display, lv_display_t *root)
{
    port_display_state_t *st = lv_display_get_driver_data(root);
#if XIAOTAI_UI_PRESENT_TASK
    if (st && st->async_active) {
        wait_inflight(root, st);
        atomic_store_explicit(&st->stop, true, memory_order_release);
        xiaotai_signal_give(&st->kick);
        (void)xiaotai_signal_take(&st->exited, XIAOTAI_WAIT_FOREVER);
        xiaotai_signal_deinit(&st->exited);
        xiaotai_signal_deinit(&st->done);
        xiaotai_signal_deinit(&st->kick);
        st->async_active = false;
    }
#endif
    lv_display_delete(root);
    if (st) {
        ui_free_aligned(st->rotated);
        ui_free_aligned(st->buf2);
        ui_free_aligned(st->buf1);
        xiaotai_mem_free(st);
    }
#if XIAOTAI_UI_HOST_PREVIEW
    const uint8_t index = display->host.index;
    if (index < HOST_PREVIEW_DISPLAYS &&
        atomic_load_explicit(&s_preview_lock_state, memory_order_acquire) == 2 &&
        preview_lock()) {
        uint8_t *old = s_preview[index].pending;
        s_preview[index] = (preview_t){0};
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

xiaotai_err_t ui_lvgl_port_drain(lv_display_t *root)
{
    port_display_state_t *st = lv_display_get_driver_data(root);
    ui_display_t *display = lv_display_get_user_data(root);
    if (!st || !display || st->rendering) return XIAOTAI_ERR_BUSY;
#if XIAOTAI_UI_PRESENT_TASK
    if (st->in_flight) {
        if (!xiaotai_signal_take(&st->done, XIAOTAI_UI_VIDEO_POLL_MS)) return XIAOTAI_ERR_TIMEOUT;
        finish_strip(root, st);
        if (st->job_err) return st->job_err;
    }
#endif
    if (st->failed || st->deferred || !ui_lvgl_port_ready(root)) return XIAOTAI_ERR_BUSY;
    const xiaotai_ui_surface_t *desc = &display->surface;
    return desc->ops.flush ? ui_surface_status_to_err(desc->ops.flush(desc->ctx, XIAOTAI_UI_VIDEO_POLL_MS))
                           : XIAOTAI_OK;
}

xiaotai_err_t ui_lvgl_port_settle(lv_display_t *root)
{
    if (!root) return XIAOTAI_ERR_INVALID_ARG;
    port_display_state_t *st = lv_display_get_driver_data(root);
#if XIAOTAI_UI_PRESENT_TASK
    wait_inflight(root, st);
#endif
    ui_display_t *display = lv_display_get_user_data(root);
    if (!display || !st) return XIAOTAI_ERR_INVALID_STATE;
    const xiaotai_ui_surface_t *desc = &display->surface;
    const xiaotai_err_t err = desc->ops.flush ? ui_surface_status_to_err(desc->ops.flush(desc->ctx, 1000U))
                                              : XIAOTAI_OK;
    if (err != XIAOTAI_OK && err != XIAOTAI_ERR_BUSY) {
        /* A fence covers every accepted strip, but an idle poll must
         * never start another refresh after the budget is exhausted. */
        if (st->presented) {
            const lv_area_t screen = {0, 0, desc->width - 1, desc->height - 1};
            present_result(display, st, &screen, err);
        } else {
            count_error(display);
        }
    }
    const bool retry = st->failed || st->deferred;
    if (st->failed) {
        st->redraws = st->redraws < MAX_REDRAWS ? st->redraws + 1 : 0;
        st->failed = false;
    } else if (!st->deferred && st->presented && err == XIAOTAI_OK) {
        st->redraws = 0;
    }
    st->deferred = false;
    if (err != XIAOTAI_ERR_BUSY) st->presented = false;
    preview_publish(display, err == XIAOTAI_OK);
    return retry ? XIAOTAI_ERR_BUSY : err;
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
