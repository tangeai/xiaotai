// SPDX-License-Identifier: MIT
/* Default L5 live boot provider (xiaotai/hal_live.h): brings up board
 * hardware once, runs the boot key check, privately owns the aligned DMA
 * display strip buffer, samples touch on an internal background task so
 * poll() stays strictly nonblocking, and exports handle-less present/poll
 * callbacks by value. Plain C11; no vendor SDK or RTOS headers. */
#include "xiaotai/hal_live.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "xiaotai/hal.h"
#include "xiaotai/hal_video_decoder.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/mem.h"
#include "xiaotai/port/os.h"
#ifdef XIAOTAI_VIDEO_PPA
#include "../../port/esp-idf/ppa_internal.h"
#endif
#include "../assembly/hal_display_strip.h"

static hal_display_strip_provider_t *s_providers;

static bool same_panel(const xiaotai_display_t *entry, const xiaotai_display_t *display)
{
    return entry && display && entry->self && entry->present &&
           entry->self == display->self && entry->present == display->present;
}

void hal_display_strip_register(hal_display_strip_provider_t *provider)
{
    if (!provider || !provider->acquire || !provider->display ||
        !provider->display->self || !provider->display->present) return;
    for (hal_display_strip_provider_t *p = s_providers; p; p = p->next)
        if (p == provider || same_panel(p->display, provider->display)) return;
    provider->next = s_providers;
    s_providers = provider;
}

void hal_display_strip_unregister(hal_display_strip_provider_t *provider)
{
    for (hal_display_strip_provider_t **link = &s_providers; *link; link = &(*link)->next) {
        if (*link != provider) continue;
        *link = provider->next;
        provider->next = NULL;
        return;
    }
}

xiaotai_err_t hal_display_strip_acquire(const xiaotai_display_t *display, size_t bytes, hal_display_strip_t *out)
{
    *out = (hal_display_strip_t){0};
    for (hal_display_strip_provider_t *p = s_providers; p; p = p->next)
        if (same_panel(p->display, display)) return p->acquire(p->display->self, bytes, out);
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

#ifndef LIVE_DISPLAY_STRIP_ROWS_MAX
#ifdef XIAOTAI_VIDEO_PPA
#define LIVE_DISPLAY_STRIP_ROWS_MAX 120U
#else
#define LIVE_DISPLAY_STRIP_ROWS_MAX 24U
#endif
#endif
#define LIVE_KEY_SELFTEST_POLLS 20U
#define LIVE_TOUCH_POLL_MS 30U
#define LIVE_COMBINED_TOUCH_POLL_MS 20U
#define LIVE_COMBINED_TOUCH_RETRY_MS 5U
#define LIVE_DISPLAY_LOCK_WAIT_MS 80U
#define LIVE_TOUCH_STACK_BYTES 3072U
#define LIVE_TOUCH_TASK_PRIORITY 3U

enum {
    LIVE_STATE_IDLE = 0,
    LIVE_STATE_RUNNING,
    LIVE_STATE_READY,
};

enum {
    LIVE_KEY_SLOT_MAIN = 0,
    LIVE_KEY_SLOT_VOL_UP,
    LIVE_KEY_SLOT_VOL_DOWN,
    LIVE_KEY_SLOT_PTT,
    LIVE_KEY_SLOT_CALL,
    LIVE_KEY_SLOT_AUX1,
    LIVE_KEY_SLOT_AUX2,
    LIVE_KEY_SLOT_COUNT,
};

typedef struct {
    const char *role;
    const char *alias;
    uint32_t cap_bit;
    uint32_t pressed_bit;
    uint32_t released_bit;
} live_key_spec_t;

static const live_key_spec_t s_key_specs[LIVE_KEY_SLOT_COUNT] = {
    [LIVE_KEY_SLOT_MAIN] = {
        .role = "main",
        .alias = NULL,
        .cap_bit = XIAOTAI_LIVE_KEY_CAP_MAIN,
        .pressed_bit = XIAOTAI_LIVE_KEY_PRESSED,
        .released_bit = XIAOTAI_LIVE_KEY_RELEASED,
    },
    [LIVE_KEY_SLOT_VOL_UP] = {
        .role = "vol_up",
        .alias = "volume_up",
        .cap_bit = XIAOTAI_LIVE_KEY_CAP_VOL_UP,
        .pressed_bit = XIAOTAI_LIVE_KEY_VOL_UP_PRESSED,
        .released_bit = XIAOTAI_LIVE_KEY_VOL_UP_RELEASED,
    },
    [LIVE_KEY_SLOT_VOL_DOWN] = {
        .role = "vol_down",
        .alias = "volume_down",
        .cap_bit = XIAOTAI_LIVE_KEY_CAP_VOL_DOWN,
        .pressed_bit = XIAOTAI_LIVE_KEY_VOL_DOWN_PRESSED,
        .released_bit = XIAOTAI_LIVE_KEY_VOL_DOWN_RELEASED,
    },
    [LIVE_KEY_SLOT_PTT] = {
        .role = "ptt",
        .alias = NULL,
        .cap_bit = XIAOTAI_LIVE_KEY_CAP_PTT,
        .pressed_bit = XIAOTAI_LIVE_KEY_PTT_PRESSED,
        .released_bit = XIAOTAI_LIVE_KEY_PTT_RELEASED,
    },
    [LIVE_KEY_SLOT_CALL] = {
        .role = "call",
        .alias = NULL,
        .cap_bit = XIAOTAI_LIVE_KEY_CAP_CALL,
        .pressed_bit = XIAOTAI_LIVE_KEY_CALL_PRESSED,
        .released_bit = XIAOTAI_LIVE_KEY_CALL_RELEASED,
    },
    [LIVE_KEY_SLOT_AUX1] = {
        .role = "aux1",
        .alias = NULL,
        .cap_bit = XIAOTAI_LIVE_KEY_CAP_AUX1,
        .pressed_bit = XIAOTAI_LIVE_KEY_AUX1_PRESSED,
        .released_bit = XIAOTAI_LIVE_KEY_AUX1_RELEASED,
    },
    [LIVE_KEY_SLOT_AUX2] = {
        .role = "aux2",
        .alias = NULL,
        .cap_bit = XIAOTAI_LIVE_KEY_CAP_AUX2,
        .pressed_bit = XIAOTAI_LIVE_KEY_AUX2_PRESSED,
        .released_bit = XIAOTAI_LIVE_KEY_AUX2_RELEASED,
    },
};

static atomic_uchar s_state = LIVE_STATE_IDLE;
static xiaotai_mutex_t s_display_lock;
static bool s_display_lock_ready;
static atomic_bool s_present_active = false;
static atomic_bool s_poll_busy = false;

static const xiaotai_display_t *s_display;
static const xiaotai_touch_t *s_touch;
static const xiaotai_input_t *s_keys[LIVE_KEY_SLOT_COUNT];
static void *s_strip_raw;
static uint16_t *s_strip;
static size_t s_strip_capacity;
static uint16_t s_strip_rows;
static bool s_strip_in_flight;
static xiaotai_rect_t s_strip_rect;
#ifdef XIAOTAI_VIDEO_PPA
static bool s_ppa_ready;
#endif
static uint32_t s_available_needs;
static xiaotai_live_display_t s_display_out;
/* Only the serialized lifecycle task borrows or releases this record. */
static xiaotai_hal_live_accel_t *s_accel_owner;

/* Single-writer (touch_sampler_task) lock-free seqlock snapshot for poll().
 * Only 1-byte and 4-byte atomics are used to stay within the M33 port contract. */
static xiaotai_task_t s_touch_task;
static atomic_bool s_touch_stop = false;
static atomic_bool s_touch_running = false;
static atomic_uint s_touch_seq = 0U; /* odd = writer active, even = stable */
static atomic_int s_touch_err = XIAOTAI_OK;
static atomic_bool s_touch_down = false;
static atomic_uint s_touch_x = 0U;
static atomic_uint s_touch_y = 0U;

/* What poll() still owes its caller; guarded by s_poll_busy. */
static uint32_t s_held_keys;  /* key edges read together with a touch error */
static uint32_t s_boot_pressed; /* pressed bits still down at the end of boot polling */
static bool s_delivered_down; /* touch state in the last delivered sample */

static size_t strip_alignment(uint8_t buffer_align)
{
    if (buffer_align != 0U && (buffer_align & (buffer_align - 1U)) != 0U) return 0U;
    size_t align = buffer_align != 0U ? (size_t)buffer_align : 4U;
    if (align < 4U) align = 4U;
    return align;
}

/* Logical -> native rectangle transform, strict inverse of touch_gt911.c:
 *   rot 0 (0°):   px = lx,              py = ly
 *   rot 1 (90°):  px = ly,              py = lw - 1 - lx
 *   rot 2 (180°): px = lw - 1 - lx,     py = lh - 1 - ly
 *   rot 3 (270°): px = lh - 1 - ly,     py = lx */
static xiaotai_rect_t rotate_rect(const xiaotai_display_desc_t *desc,
                                  uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    switch (desc->rotation) {
    case 1U:
        return (xiaotai_rect_t){
            .x = y,
            .y = (uint16_t)(desc->width - x - w),
            .width = h,
            .height = w,
        };
    case 2U:
        return (xiaotai_rect_t){
            .x = (uint16_t)(desc->width - x - w),
            .y = (uint16_t)(desc->height - y - h),
            .width = w,
            .height = h,
        };
    case 3U:
        return (xiaotai_rect_t){
            .x = (uint16_t)(desc->height - y - h),
            .y = x,
            .width = h,
            .height = w,
        };
    default:
        return (xiaotai_rect_t){.x = x, .y = y, .width = w, .height = h};
    }
}

static void rotate_rgb565(uint8_t rotation, uint16_t w, uint16_t h,
                          const uint16_t *src, uint16_t *dst)
{
    enum { TILE = 16U };
    switch (rotation) {
    case 1U:
        for (uint16_t by = 0U; by < h; by = (uint16_t)(by + TILE)) {
            const uint16_t y_end = (uint16_t)(by + TILE < h ? by + TILE : h);
            for (uint16_t bx = 0U; bx < w; bx = (uint16_t)(bx + TILE)) {
                const uint16_t x_end = (uint16_t)(bx + TILE < w ? bx + TILE : w);
                for (uint16_t sy = by; sy < y_end; ++sy) {
                    const uint16_t *row = src + (size_t)sy * w;
                    for (uint16_t sx = bx; sx < x_end; ++sx) {
                        dst[(size_t)(w - 1U - sx) * h + sy] = row[sx];
                    }
                }
            }
        }
        break;
    case 2U:
        for (uint16_t sy = 0U; sy < h; ++sy) {
            const uint16_t *row = src + (size_t)sy * w;
            uint16_t *out_row = dst + (size_t)(h - 1U - sy) * w;
            for (uint16_t sx = 0U; sx < w; ++sx) {
                out_row[w - 1U - sx] = row[sx];
            }
        }
        break;
    case 3U:
        for (uint16_t by = 0U; by < h; by = (uint16_t)(by + TILE)) {
            const uint16_t y_end = (uint16_t)(by + TILE < h ? by + TILE : h);
            for (uint16_t bx = 0U; bx < w; bx = (uint16_t)(bx + TILE)) {
                const uint16_t x_end = (uint16_t)(bx + TILE < w ? bx + TILE : w);
                for (uint16_t sy = by; sy < y_end; ++sy) {
                    const uint16_t *row = src + (size_t)sy * w;
                    const size_t dx = (size_t)(h - 1U - sy);
                    for (uint16_t sx = bx; sx < x_end; ++sx) {
                        dst[(size_t)sx * h + dx] = row[sx];
                    }
                }
            }
        }
        break;
    default:
        memcpy(dst, src, (size_t)w * (size_t)h * sizeof(uint16_t));
        break;
    }
}

#ifdef XIAOTAI_VIDEO_PPA
static int map_ppa_surface_err(xiaotai_err_t err)
{
    switch (err) {
    case XIAOTAI_OK: return XIAOTAI_UI_SURFACE_OK;
    case XIAOTAI_ERR_INVALID_ARG:
    case XIAOTAI_ERR_INVALID_SIZE: return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    case XIAOTAI_ERR_INVALID_STATE: return XIAOTAI_UI_SURFACE_ERR_INVALID_STATE;
    case XIAOTAI_ERR_NOT_SUPPORTED: return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    case XIAOTAI_ERR_BUSY: return XIAOTAI_UI_SURFACE_ERR_BUSY;
    case XIAOTAI_ERR_TIMEOUT: return XIAOTAI_UI_SURFACE_ERR_TIMEOUT;
    default: return XIAOTAI_UI_SURFACE_ERR_FAIL;
    }
}

static int live_ppa_fill(void *ctx, const xiaotai_ui_surface_buffer_t *dst,
                         const xiaotai_ui_surface_rect_t *dst_rect, uint32_t color)
{
    if (ctx || !s_ppa_ready || !s_accel_owner) return XIAOTAI_UI_SURFACE_ERR_INVALID_STATE;
    if (!dst || !dst->pixels || !dst_rect) return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    if (dst->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565) return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    if (dst->width == 0U || dst->height == 0U || dst_rect->width == 0U || dst_rect->height == 0U) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    if ((uint32_t)dst_rect->x + dst_rect->width > dst->width ||
        (uint32_t)dst_rect->y + dst_rect->height > dst->height) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    if (dst->stride_bytes != 0U && dst->stride_bytes != (uint32_t)dst->width * 2U) {
        return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    }
    if ((uint64_t)dst->width * (uint64_t)dst->height * 2ULL > (uint64_t)dst->size_bytes) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    const xiaotai_err_t err = xt_ppa_fill_rgb565((uint8_t *)dst->pixels, dst->size_bytes,
                                                 dst->width, dst->height,
                                                 dst_rect->x, dst_rect->y,
                                                 dst_rect->width, dst_rect->height,
                                                 (uint16_t)(color & 0xFFFFU));
    return map_ppa_surface_err(err);
}

static int live_ppa_blit(void *ctx, const xiaotai_ui_surface_buffer_t *src,
                         const xiaotai_ui_surface_rect_t *src_rect,
                         const xiaotai_ui_surface_buffer_t *dst,
                         const xiaotai_ui_surface_rect_t *dst_rect,
                         uint8_t rotation_qturns)
{
    if (ctx || !s_ppa_ready || !s_accel_owner) return XIAOTAI_UI_SURFACE_ERR_INVALID_STATE;
    if (!src || !src->pixels || !src_rect || !dst || !dst->pixels || !dst_rect) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    if (src->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565 ||
        dst->pixel_format != XIAOTAI_UI_SURFACE_PIXEL_RGB565 || rotation_qturns > 3U) {
        return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    }
    if (src->width == 0U || src->height == 0U || dst->width == 0U || dst->height == 0U ||
        src_rect->width == 0U || src_rect->height == 0U || dst_rect->width == 0U || dst_rect->height == 0U) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    if ((uint32_t)src_rect->x + src_rect->width > src->width ||
        (uint32_t)src_rect->y + src_rect->height > src->height ||
        (uint32_t)dst_rect->x + dst_rect->width > dst->width ||
        (uint32_t)dst_rect->y + dst_rect->height > dst->height) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    const uint32_t src_stride = src->stride_bytes ? src->stride_bytes : (uint32_t)src->width * 2U;
    if (src_stride < (uint32_t)src->width * 2U ||
        (uint64_t)src->height * (uint64_t)src_stride > (uint64_t)src->size_bytes) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    if ((src_stride & 1U) != 0U || src_stride / 2U > UINT16_MAX) {
        return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    }
    if (dst->stride_bytes != 0U && dst->stride_bytes != (uint32_t)dst->width * 2U) {
        return XIAOTAI_UI_SURFACE_ERR_NOT_SUPPORTED;
    }
    if ((uint64_t)dst->width * (uint64_t)dst->height * 2ULL > (uint64_t)dst->size_bytes) {
        return XIAOTAI_UI_SURFACE_ERR_INVALID_ARG;
    }
    /* ui_surface_accel.blit specifies clockwise quarter turns; PPA SRM uses CCW. */
    const uint8_t ccw = (uint8_t)((4U - (rotation_qturns & 3U)) & 3U);
    const xt_ppa_srm_rgb565_t op = {
        .src = (const uint8_t *)src->pixels,
        .src_stride_bytes = src_stride,
        .src_pic_w = (uint16_t)(src_stride / 2U),
        .src_pic_h = src->height,
        .src_x = src_rect->x,
        .src_y = src_rect->y,
        .src_w = src_rect->width,
        .src_h = src_rect->height,
        .src_swap_bytes = false,
        .dst = (uint8_t *)dst->pixels,
        .dst_capacity = dst->size_bytes,
        .dst_pic_w = dst->width,
        .dst_pic_h = dst->height,
        .dst_x = dst_rect->x,
        .dst_y = dst_rect->y,
        .dst_w = dst_rect->width,
        .dst_h = dst_rect->height,
        .ccw_qturns = ccw,
        .flush_dst_before = true,
        .require_exact_dst = false,
        .clear_uncovered_dst = true,
    };
    return map_ppa_surface_err(xt_ppa_srm_rgb565(&op));
}

static const xiaotai_ui_surface_accel_t s_ppa_accel = {
    .fill = live_ppa_fill,
    .blit = live_ppa_blit,
};
#endif

static void rotate_legacy_touch(const xiaotai_display_desc_t *desc, xiaotai_touch_point_t *point)
{
    if (desc->rotation == 0U) return;
    const bool swapped = (desc->rotation == 1U || desc->rotation == 3U);
    const uint16_t nw = swapped ? desc->height : desc->width;
    const uint16_t nh = swapped ? desc->width : desc->height;
    const uint16_t px = point->x;
    const uint16_t py = point->y;
    if (px >= nw || py >= nh) return;
    switch (desc->rotation) {
    case 1U:
        point->x = (uint16_t)(nh - 1U - py);
        point->y = px;
        break;
    case 2U:
        point->x = (uint16_t)(nw - 1U - px);
        point->y = (uint16_t)(nh - 1U - py);
        break;
    case 3U:
        point->x = py;
        point->y = (uint16_t)(nw - 1U - px);
        break;
    default:
        break;
    }
}

static void publish_touch_sample(xiaotai_err_t err, bool down, uint16_t x, uint16_t y)
{
    const unsigned seq = atomic_load_explicit(&s_touch_seq, memory_order_relaxed);
    atomic_store_explicit(&s_touch_seq, seq + 1U, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&s_touch_err, (int)err, memory_order_relaxed);
    atomic_store_explicit(&s_touch_down, down, memory_order_relaxed);
    atomic_store_explicit(&s_touch_x, (unsigned)x, memory_order_relaxed);
    atomic_store_explicit(&s_touch_y, (unsigned)y, memory_order_relaxed);
    atomic_store_explicit(&s_touch_seq, seq + 2U, memory_order_release);
}

static xiaotai_err_t read_touch_snapshot(bool *down, uint16_t *x, uint16_t *y)
{
    for (unsigned tries = 0U; tries < 2U; ++tries) {
        const unsigned s1 = atomic_load_explicit(&s_touch_seq, memory_order_acquire);
        if ((s1 & 1U) != 0U) return XIAOTAI_ERR_BUSY;
        const xiaotai_err_t err = (xiaotai_err_t)atomic_load_explicit(&s_touch_err, memory_order_relaxed);
        const bool d = atomic_load_explicit(&s_touch_down, memory_order_relaxed);
        const uint16_t px = (uint16_t)atomic_load_explicit(&s_touch_x, memory_order_relaxed);
        const uint16_t py = (uint16_t)atomic_load_explicit(&s_touch_y, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        const unsigned s2 = atomic_load_explicit(&s_touch_seq, memory_order_relaxed);
        if (s1 == s2) {
            if (err != XIAOTAI_OK) return err;
            *down = d;
            *x = px;
            *y = py;
            return XIAOTAI_OK;
        }
    }
    return XIAOTAI_ERR_BUSY;
}

static void publish_touch_result(xiaotai_err_t err, const xiaotai_touch_point_t *point, size_t count)
{
    if (err == XIAOTAI_OK) {
        publish_touch_sample(XIAOTAI_OK, count > 0U,
                             count > 0U ? point->x : 0U,
                             count > 0U ? point->y : 0U);
    } else {
        publish_touch_sample(err, false, 0U, 0U);
    }
}

/* Standalone touch controller (xiaotai_hal_touch(0)) is decoupled from the
 * display transport and never contends for s_display_busy. */
static void standalone_touch_sampler_task(void *arg)
{
    const xiaotai_touch_t *touch = (const xiaotai_touch_t *)arg;
    while (!atomic_load_explicit(&s_touch_stop, memory_order_acquire)) {
        xiaotai_touch_point_t point = {.x = 0U};
        size_t count = 0U;
        const xiaotai_err_t err = touch->read(touch->self, &point, 1U, &count);
        if (atomic_load_explicit(&s_touch_stop, memory_order_acquire)) break;
        publish_touch_result(err, &point, count);
        (void)xiaotai_task_wait_notify(LIVE_TOUCH_POLL_MS);
    }
    atomic_store_explicit(&s_touch_running, false, memory_order_release);
    xiaotai_task_exit();
}

/* Legacy display->read_touch shares the display engine serialization lock with
 * display->present(). */
static void legacy_touch_sampler_task(void *arg)
{
    const xiaotai_display_t *display = (const xiaotai_display_t *)arg;
    while (!atomic_load_explicit(&s_touch_stop, memory_order_acquire)) {
        /* A strip in progress is not a sample. Yield briefly and retry
         * without overwriting the snapshot or overlapping part calls. */
        uint32_t wait_ms = LIVE_COMBINED_TOUCH_RETRY_MS;
        if (xiaotai_mutex_lock(&s_display_lock, 0U)) {
            xiaotai_touch_point_t point = {.x = 0U};
            size_t count = 0U;
            const xiaotai_err_t err = display->read_touch(display->self, &point, 1U, &count);
            xiaotai_mutex_unlock(&s_display_lock);
            if (atomic_load_explicit(&s_touch_stop, memory_order_acquire)) break;
            if (err == XIAOTAI_OK && count > 0U) {
                rotate_legacy_touch(&display->desc, &point);
            }
            publish_touch_result(err, &point, count);
            wait_ms = err == XIAOTAI_OK ? LIVE_COMBINED_TOUCH_POLL_MS : LIVE_TOUCH_POLL_MS;
        }
        (void)xiaotai_task_wait_notify(wait_ms);
    }
    atomic_store_explicit(&s_touch_running, false, memory_order_release);
    xiaotai_task_exit();
}

/* Serialized by s_present_active, including failed lock attempts. */
typedef struct {
    int64_t start;
    unsigned lock_ms, probe_ms, ppa_ms, sw_ms, present_ms;
} refresh_time_t;

static unsigned duration_ms(int64_t start)
{
    return (unsigned)((xiaotai_time_us() - start) / 1000);
}

static xiaotai_err_t finish_present(const refresh_time_t *t, const char *stage, xiaotai_err_t err,
                                    bool locked)
{
    static unsigned timeouts, slow;
    const bool timeout = !locked || err == XIAOTAI_ERR_TIMEOUT;
    const unsigned total = duration_ms(t->start);
    if (locked) xiaotai_mutex_unlock(&s_display_lock);
    if (timeout || total >= 40U) {
        const unsigned n = timeout ? ++timeouts : ++slow;
        if (n == 1U || n % 64U == 0U) {
            XIAOTAI_LOGW("live_display", "stage=%s lock_ms=%u probe_ms=%u ppa_ms=%u sw_ms=%u present_ms=%u total_ms=%u err=%d timeouts=%u slow=%u",
                         stage, t->lock_ms, t->probe_ms, t->ppa_ms, t->sw_ms, t->present_ms, total, (int)err, timeouts, slow);
        }
    }
    atomic_store_explicit(&s_present_active, false, memory_order_release);
    return err;
}

static xiaotai_err_t live_display_present(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                                          const uint16_t *rgb565)
{
    if (atomic_load_explicit(&s_state, memory_order_acquire) != LIVE_STATE_READY || !s_display || !s_strip) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (!rgb565 || w == 0U || h == 0U || h > s_strip_rows) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const xiaotai_display_desc_t *desc = &s_display->desc;
    if ((uint32_t)x + (uint32_t)w > (uint32_t)desc->width ||
        (uint32_t)y + (uint32_t)h > (uint32_t)desc->height) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    const xiaotai_rect_t rect = rotate_rect(desc, x, y, w, h);
    if ((desc->flags & XIAOTAI_DISPLAY_EVEN_AREAS) != 0U && ((rect.x | rect.width) & 1U) != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if ((desc->flags & XIAOTAI_DISPLAY_EVEN_ROWS) != 0U && ((rect.y | rect.height) & 1U) != 0U) {
        return XIAOTAI_ERR_INVALID_ARG;
    }
    if (atomic_exchange_explicit(&s_present_active, true, memory_order_acquire)) {
        return XIAOTAI_ERR_BUSY;
    }
    /* Wait briefly with priority inheritance if the legacy touch sampler is
     * mid-I2C read, instead of immediately failing BUSY and aborting the frame. */
    refresh_time_t timing = {.start = xiaotai_time_us()};
    const bool locked = xiaotai_mutex_lock(&s_display_lock, LIVE_DISPLAY_LOCK_WAIT_MS);
    timing.lock_ms = duration_ms(timing.start);
    if (!locked) return finish_present(&timing, "lock", XIAOTAI_ERR_BUSY, false);

    /* Strip occupancy fence: if a prior present() timed out or failed while DMA
     * may still be reading s_strip, never overwrite s_strip (via PPA DMA2D or
     * CPU rotation) until the display adapter confirms the old job drained by
     * succeeding on the unmodified s_strip. */
    if (s_strip_in_flight) {
        const int64_t probe_start = xiaotai_time_us();
        const xiaotai_err_t probe = s_display->present(s_display->self, &s_strip_rect, s_strip);
        timing.probe_ms = duration_ms(probe_start);
        if (probe != XIAOTAI_OK) return finish_present(&timing, "probe", probe, true);
        s_strip_in_flight = false;
    }

    bool rotated_hw = false;
    uint16_t *target = s_strip;
#ifdef XIAOTAI_VIDEO_PPA
    hal_display_strip_t slot;
    const xiaotai_err_t slot_err = hal_display_strip_acquire(s_display, s_strip_capacity, &slot);
    if (slot_err != XIAOTAI_OK && slot_err != XIAOTAI_ERR_NOT_SUPPORTED)
        return finish_present(&timing, "strip", slot_err, true);
    if (slot.data) target = (uint16_t *)*slot.data;
    if (s_ppa_ready && desc->rotation != 0U && s_strip_capacity <= UINT32_MAX) {
        const xt_ppa_srm_rgb565_t op = {
            .src = (const uint8_t *)rgb565,
            .src_stride_bytes = (uint32_t)w * 2U,
            .src_pic_w = w,
            .src_pic_h = h,
            .src_x = 0U,
            .src_y = 0U,
            .src_w = w,
            .src_h = h,
            .src_swap_bytes = false,
            .dst = (uint8_t *)target,
            .dst_owner = slot.data,
            .dst_capacity = (uint32_t)s_strip_capacity,
            .dst_pic_w = rect.width,
            .dst_pic_h = rect.height,
            .dst_x = 0U,
            .dst_y = 0U,
            .dst_w = rect.width,
            .dst_h = rect.height,
            .ccw_qturns = desc->rotation,
            .flush_dst_before = false,
            .require_exact_dst = true,
            .clear_uncovered_dst = false,
        };
        const int64_t ppa_start = xiaotai_time_us();
        /* On timeout the backend keeps the detached slot until its IRQ.
         * Use the independent renderer buffer for immediate CPU fallback. */
        rotated_hw = xt_ppa_srm_rgb565(&op) == XIAOTAI_OK;
        if (slot.data && !*slot.data) {
            *slot.capacity = 0;
            target = s_strip;
        }
        timing.ppa_ms = duration_ms(ppa_start);
    }
#endif
    if (!rotated_hw) {
        const int64_t sw_start = xiaotai_time_us();
        rotate_rgb565(desc->rotation, w, h, rgb565, target);
        timing.sw_ms = duration_ms(sw_start);
    }
    const int64_t present_start = xiaotai_time_us();
    const xiaotai_err_t err = s_display->present(s_display->self, &rect, target);
    timing.present_ms = duration_ms(present_start);
    if (target == s_strip && err != XIAOTAI_OK && err != XIAOTAI_ERR_BUSY &&
        err != XIAOTAI_ERR_INVALID_ARG && err != XIAOTAI_ERR_INVALID_STATE) {
        s_strip_in_flight = true;
        s_strip_rect = rect;
    }

    return finish_present(&timing, "present", err, true);
}

#ifdef XIAOTAI_VIDEO_PPA
typedef struct {
    int64_t since, copy, hw, dsi, total;
    unsigned n, errors;
} video_stats_t;

static video_stats_t s_video_stats;
static xiaotai_critical_t s_video_stats_lock;

static bool prepare_ppa(void)
{
    const xiaotai_err_t err = xt_ppa_prewarm();
    if (err != XIAOTAI_OK) {
        XIAOTAI_LOGW("live_display", "hardware PPA prewarm failed: err=%d (using SW)", (int)err);
        return false;
    }
    static bool stats_initialized;
    if (!stats_initialized) {
        xiaotai_critical_init(&s_video_stats_lock);
        stats_initialized = true;
    }
    s_video_stats = (video_stats_t){0};
    return true;
}

static void record_video(int64_t begin, const xt_ppa_fit_t *fit, int64_t dsi, xiaotai_err_t err)
{
    const int64_t end = xiaotai_time_us();
    /* BUSY can arrive from a second caller. Keep logging outside the lock. */
    xiaotai_critical_enter(&s_video_stats_lock);
    video_stats_t *s = &s_video_stats;
    if (!s->n || begin < s->since) s->since = begin;
    ++s->n;
    s->errors += err != XIAOTAI_OK;
    s->copy += fit->in_copy_us;
    s->hw += fit->hw_us;
    s->dsi += dsi;
    s->total += end > begin ? end - begin : 0;
    if (end - s->since < 2000000) {
        xiaotai_critical_exit(&s_video_stats_lock);
        return;
    }
    const video_stats_t sample = *s;
    *s = (video_stats_t){0};
    xiaotai_critical_exit(&s_video_stats_lock);
    XIAOTAI_LOGI("live_display", "direct_video n=%u in_copy_us=%u ppa_hw_us=%u dsi_us=%u total_us=%u err=%u",
                 sample.n, (unsigned)(sample.copy / sample.n), (unsigned)(sample.hw / sample.n),
                 (unsigned)(sample.dsi / sample.n), (unsigned)(sample.total / sample.n), sample.errors);
}

static hal_display_strip_provider_t *video_provider(void)
{
    if (!s_ppa_ready || !s_display || !s_display_out.present) return NULL;
    for (hal_display_strip_provider_t *p = s_providers; p; p = p->next)
        if (p->acquire_video && same_panel(p->display, s_display)) return p;
    return NULL;
}

static xiaotai_err_t video_area(const xiaotai_live_video_frame_t *src, const xiaotai_ui_surface_rect_t *dst,
                                xiaotai_rect_t *area)
{
    const xiaotai_display_desc_t *desc = &s_display->desc;
    if (!src || !src->pixels || !dst || !src->width || !src->height || !dst->width || !dst->height ||
        src->rotation_deg > 270U || src->rotation_deg % 90U ||
        src->stride_bytes < (uint32_t)src->width * 2U ||
        (uint64_t)src->stride_bytes * src->height > src->size ||
        (uint32_t)dst->x + dst->width > desc->width || (uint32_t)dst->y + dst->height > desc->height)
        return XIAOTAI_ERR_INVALID_ARG;
    if (desc->pixel != XIAOTAI_PIXEL_RGB565 || desc->rotation > 3U ||
        (src->stride_bytes & 1U) || src->stride_bytes / 2U > UINT16_MAX)
        return XIAOTAI_ERR_NOT_SUPPORTED;
    *area = rotate_rect(desc, dst->x, dst->y, dst->width, dst->height);
    if (((desc->flags & XIAOTAI_DISPLAY_EVEN_AREAS) && ((area->x | area->width) & 1U)) ||
        ((desc->flags & XIAOTAI_DISPLAY_EVEN_ROWS) && ((area->y | area->height) & 1U)))
        return XIAOTAI_ERR_NOT_SUPPORTED;
    return XIAOTAI_OK;
}

static xiaotai_err_t submit_video(hal_display_strip_provider_t *p, const xiaotai_live_video_frame_t *src,
                                  const xiaotai_rect_t *area, xt_ppa_fit_t *fit, int64_t *dsi_us)
{
    hal_display_strip_t slot = {0};
    xiaotai_err_t err = p->acquire_video(s_display->self, area, &slot);
    if (err != XIAOTAI_OK) return err;
    /* Acquisition drained the previous display job. Never re-submit an
     * old fallback strip over a newer video frame on the next UI flush. */
    s_strip_in_flight = false;
    if (!slot.data || !*slot.data || !slot.capacity || *slot.capacity > UINT32_MAX ||
        (uint64_t)area->width * area->height * 2U > *slot.capacity ||
        (((uintptr_t)*slot.data | *slot.capacity) & 127U)) return XIAOTAI_ERR_NOT_SUPPORTED;

    const unsigned rotation = s_display->desc.rotation;
    const bool swap = (s_display->desc.flags & XIAOTAI_DISPLAY_SWAP_BYTES) != 0;
    if (swap) fit->background = (uint16_t)((fit->background >> 8) | (fit->background << 8));
    fit->reverse_x = rotation == 2 || rotation == 3;
    fit->reverse_y = rotation == 1 || rotation == 2;
    const xt_ppa_srm_rgb565_t op = {
        .src = src->pixels, .src_stride_bytes = src->stride_bytes,
        .src_pic_w = src->stride_bytes / 2U, .src_pic_h = src->height,
        .src_w = src->width, .src_h = src->height, .src_swap_bytes = src->swap_bytes != swap,
        .dst = *slot.data, .dst_capacity = *slot.capacity, .dst_owner = slot.data,
        .dst_pic_w = area->width, .dst_pic_h = area->height, .dst_w = area->width, .dst_h = area->height,
        .ccw_qturns = (rotation + 4U - src->rotation_deg / 90U) & 3U, .fit = fit,
    };
    err = xt_ppa_srm_rgb565(&op);
    if (!*slot.data) *slot.capacity = 0;
    if (err != XIAOTAI_OK) return err;
    const int64_t begin = xiaotai_time_us();
    err = s_display->present(s_display->self, area, *slot.data);
    const int64_t end = xiaotai_time_us();
    *dsi_us = end > begin ? end - begin : 0;
    return err;
}

static xiaotai_err_t present_video_rect(void *ctx, const xiaotai_live_video_frame_t *src,
                                        const xiaotai_ui_surface_rect_t *dst, uint16_t bg)
{
    if (atomic_load_explicit(&s_state, memory_order_acquire) != LIVE_STATE_READY || !s_display)
        return XIAOTAI_ERR_INVALID_STATE;
    const int64_t begin = xiaotai_time_us();
    xt_ppa_fit_t fit = {.background = bg};
    int64_t dsi_us = 0;
    xiaotai_rect_t area;
    xiaotai_err_t err = ctx ? video_area(src, dst, &area) : XIAOTAI_ERR_INVALID_ARG;
    if (!err && ctx != video_provider()) err = XIAOTAI_ERR_NOT_SUPPORTED;
    if (!err) {
        err = XIAOTAI_ERR_BUSY;
        if (!atomic_exchange_explicit(&s_present_active, true, memory_order_acquire)) {
            if (xiaotai_mutex_lock(&s_display_lock, LIVE_DISPLAY_LOCK_WAIT_MS)) {
                err = submit_video(ctx, src, &area, &fit, &dsi_us);
                xiaotai_mutex_unlock(&s_display_lock);
                if (err != XIAOTAI_OK && err != XIAOTAI_ERR_BUSY && err != XIAOTAI_ERR_TIMEOUT &&
                    err != XIAOTAI_ERR_NOT_SUPPORTED) err = XIAOTAI_FAIL;
            }
            atomic_store_explicit(&s_present_active, false, memory_order_release);
        }
    }
    record_video(begin, &fit, dsi_us, err);
    return err;
}
#endif

xiaotai_hal_live_video_presenter_t xiaotai_hal_live_video_presenter(void)
{
#ifdef XIAOTAI_VIDEO_PPA
    if (atomic_load_explicit(&s_state, memory_order_acquire) == LIVE_STATE_READY) {
        hal_display_strip_provider_t *p = video_provider();
        if (p) return (xiaotai_hal_live_video_presenter_t){.present_video_rect = present_video_rect, .ctx = p};
    }
#endif
    return (xiaotai_hal_live_video_presenter_t){0};
}

static bool has_any_key(const xiaotai_input_t *const keys[LIVE_KEY_SLOT_COUNT])
{
    for (size_t i = 0U; i < LIVE_KEY_SLOT_COUNT; ++i) {
        if (keys[i]) return true;
    }
    return false;
}

static bool match_key_slot(const char *role, size_t *slot_out)
{
    if (!role || !*role) return false;
    for (size_t i = 0U; i < LIVE_KEY_SLOT_COUNT; ++i) {
        if (strcmp(role, s_key_specs[i].role) == 0 ||
            (s_key_specs[i].alias && strcmp(role, s_key_specs[i].alias) == 0)) {
            *slot_out = i;
            return true;
        }
    }
    return false;
}

static bool key_already_bound(const xiaotai_input_t *const keys[LIVE_KEY_SLOT_COUNT],
                              const xiaotai_input_t *part)
{
    for (size_t i = 0U; i < LIVE_KEY_SLOT_COUNT; ++i) {
        if (keys[i] == part) return true;
    }
    return false;
}

static bool discover_keys(const xiaotai_input_t *keys[LIVE_KEY_SLOT_COUNT], uint32_t *declared_keys_out)
{
    memset(keys, 0, sizeof(*keys) * LIVE_KEY_SLOT_COUNT);
    uint32_t declared = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT;
    bool any = false;

    for (size_t i = 0U; ; ++i) {
        const xiaotai_input_t *part = xiaotai_hal_input(i);
        if (!part) break;
        if (part->desc.kind != XIAOTAI_INPUT_BUTTON) continue;
        size_t slot = 0U;
        if (!match_key_slot(part->desc.role, &slot)) continue;
        if (keys[slot] || key_already_bound(keys, part)) continue;
        keys[slot] = part;
        declared |= s_key_specs[slot].cap_bit;
        any = true;
    }

    *declared_keys_out = declared;
    return any;
}

static uint32_t map_key_edges(const xiaotai_input_t *key, uint32_t pressed_bit, uint32_t released_bit)
{
    if (!key || !key->poll) return 0U;
    const uint32_t raw = key->poll(key->self);
    if ((s_boot_pressed & pressed_bit) && (raw & (XIAOTAI_INPUT_PRESSED | XIAOTAI_INPUT_RELEASED))) {
        s_boot_pressed &= ~pressed_bit;
        if (raw & XIAOTAI_INPUT_RELEASED) return 0U;
    }
    uint32_t mapped = 0U;
    if ((raw & XIAOTAI_INPUT_PRESSED) != 0U) mapped |= pressed_bit;
    if ((raw & XIAOTAI_INPUT_RELEASED) != 0U) mapped |= released_bit;
    return mapped;
}

static xiaotai_err_t live_display_poll(xiaotai_live_input_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_load_explicit(&s_state, memory_order_acquire) != LIVE_STATE_READY ||
        (!s_display && !s_touch && !has_any_key(s_keys))) {
        return XIAOTAI_ERR_INVALID_STATE;
    }
    if (atomic_exchange_explicit(&s_poll_busy, true, memory_order_acquire)) {
        return XIAOTAI_ERR_BUSY;
    }

    xiaotai_live_input_t sample = {.down = false};
    xiaotai_err_t touch_err = XIAOTAI_OK;
    if (atomic_load_explicit(&s_touch_running, memory_order_acquire)) {
        touch_err = read_touch_snapshot(&sample.down, &sample.x, &sample.y);
    }
    const bool held = s_held_keys != 0U;
    if (held) {
        /* On their own: edges the drivers have by now wait for the next poll,
         * so a press and its release never share one sample. */
        sample.keys = s_held_keys;
    } else {
        for (size_t i = 0U; i < LIVE_KEY_SLOT_COUNT; ++i) {
            sample.keys |= map_key_edges(s_keys[i], s_key_specs[i].pressed_bit, s_key_specs[i].released_bit);
        }
    }
    if (touch_err != XIAOTAI_OK) {
        if (!held) {
            /* One result cannot carry both: report the error now, *out
             * untouched, and hand the edges over at the next poll. */
            s_held_keys = sample.keys;
            atomic_store_explicit(&s_poll_busy, false, memory_order_release);
            return touch_err;
        }
        /* Still failing, but this error was reported last time and the edges
         * must not wait for the panel to recover: letting the talk key go
         * closes the microphone. Where the finger is now is unknown. Keep down
         * as last delivered, so recovery is no second landing, at a point off
         * every panel, so the key sets off no press the UI still holds back. */
        sample.down = s_delivered_down;
        sample.x = UINT16_MAX;
        sample.y = UINT16_MAX;
    }

    s_held_keys = 0U;
    s_delivered_down = sample.down;
    *out = sample;
    atomic_store_explicit(&s_poll_busy, false, memory_order_release);
    return XIAOTAI_OK;
}

static xiaotai_err_t clear_display_black(const xiaotai_display_t *display, const uint16_t *zero_strip,
                                         uint16_t strip_rows)
{
    const xiaotai_display_desc_t *desc = &display->desc;
    const uint16_t width = desc->width;
    const uint32_t height = desc->height;
    for (uint32_t y = 0U; y < height;) {
        const uint16_t rows = (uint16_t)(height - y < strip_rows ? height - y : strip_rows);
        const xiaotai_rect_t area = rotate_rect(desc, 0U, (uint16_t)y, width, rows);
        const xiaotai_err_t err = display->present(display->self, &area, zero_strip);
        if (err != XIAOTAI_OK) return err;
        y += rows;
    }
    return XIAOTAI_OK;
}

typedef struct {
    const xiaotai_display_t *display;
    const uint16_t *strip;
    uint16_t rows;
    bool called;
    xiaotai_err_t touch_error;
} first_frame_t;

static xiaotai_err_t bind_first_frame(void *ctx, const xiaotai_display_handles_t *handles, bool *released)
{
    first_frame_t *frame = ctx;
    if (!handles || !released || frame->called) return XIAOTAI_ERR_INVALID_ARG;
    frame->called = true;
    frame->touch_error = handles->touch_error;
    if (frame->touch_error != XIAOTAI_OK) {
        XIAOTAI_LOGE("live_display", "combined touch open failed: err=%d; touch disabled", (int)frame->touch_error);
    }
    const xiaotai_err_t err = clear_display_black(frame->display, frame->strip, frame->rows);
    /* The binder borrows no native handles. The driver owns any pending DMA. */
    *released = true;
    return err;
}

static xiaotai_err_t prepare_keys(const xiaotai_input_t *const *keys, size_t count)
{
    bool any = false;
    for (size_t i = 0U; i < count; ++i) {
        if (!keys[i]) continue;
        any = true;
        if (!keys[i]->open || !keys[i]->poll) return XIAOTAI_ERR_NOT_SUPPORTED;
        const xiaotai_err_t err = keys[i]->open(keys[i]->self);
        if (err != XIAOTAI_OK) return err;
    }
    if (!any) return XIAOTAI_OK;

    /* Drain startup gestures (20 x 10 ms). A button edge is not a hardware failure. */
    s_boot_pressed = 0U;
    for (unsigned poll = 0U; poll < LIVE_KEY_SELFTEST_POLLS; ++poll) {
        for (size_t i = 0U; i < count; ++i) {
            if (!keys[i]) continue;
            const uint32_t raw = keys[i]->poll(keys[i]->self);
            if (raw & XIAOTAI_INPUT_PRESSED) s_boot_pressed |= s_key_specs[i].pressed_bit;
            if (raw & XIAOTAI_INPUT_RELEASED) s_boot_pressed &= ~s_key_specs[i].pressed_bit;
        }
        xiaotai_delay_ms(XIAOTAI_INPUT_POLL_MS);
    }
    return XIAOTAI_OK;
}

static bool accel_empty(const xiaotai_hal_live_accel_t *loan)
{
    return !loan->ops.fill && !loan->ops.blit && !loan->ctx;
}

xiaotai_err_t xiaotai_hal_live_accel_borrow(xiaotai_hal_live_accel_t *out)
{
    if (!out) return XIAOTAI_ERR_INVALID_ARG;
    if (atomic_load_explicit(&s_state, memory_order_acquire) != LIVE_STATE_READY ||
        xiaotai_framework_active() || s_accel_owner) return XIAOTAI_ERR_INVALID_STATE;
    if (!accel_empty(out)) return XIAOTAI_ERR_INVALID_ARG;
#ifdef XIAOTAI_VIDEO_PPA
    if (s_display_out.present && s_ppa_ready) {
        *out = (xiaotai_hal_live_accel_t){.ops = s_ppa_accel};
        s_accel_owner = out;
        return XIAOTAI_OK;
    }
#endif
    return XIAOTAI_ERR_NOT_SUPPORTED;
}

xiaotai_err_t xiaotai_hal_live_accel_release(xiaotai_hal_live_accel_t *loan)
{
    if (!loan) return XIAOTAI_ERR_INVALID_ARG;
    if (accel_empty(loan)) return XIAOTAI_OK;
    if (xiaotai_framework_active() || loan != s_accel_owner) return XIAOTAI_ERR_INVALID_STATE;
    *loan = (xiaotai_hal_live_accel_t){.ctx = NULL};
    s_accel_owner = NULL;
    return XIAOTAI_OK;
}

xiaotai_err_t xiaotai_hal_live_prepare(uint32_t *available_needs, xiaotai_live_display_t *out)
{
    if (!available_needs || !out) return XIAOTAI_ERR_INVALID_ARG;

    unsigned char expected = LIVE_STATE_IDLE;
    if (!atomic_compare_exchange_strong_explicit(&s_state, &expected, LIVE_STATE_RUNNING,
                                                 memory_order_acq_rel, memory_order_acquire)) {
        if (expected == LIVE_STATE_READY) {
            *available_needs = s_available_needs;
            memcpy(out, &s_display_out, sizeof(*out));
            return XIAOTAI_OK;
        }
        return XIAOTAI_ERR_BUSY;
    }

    void *strip_raw = NULL;
    uint16_t *strip = NULL;
    size_t strip_capacity = 0U;
    uint16_t strip_rows = 0U;
#ifdef XIAOTAI_VIDEO_PPA
    bool ppa_ready = false;
#endif
    bool backlight_on = false;
    bool touch_opened = false;
    const xiaotai_display_t *display = NULL;
    const xiaotai_touch_t *touch = NULL;
    const xiaotai_input_t *keys[LIVE_KEY_SLOT_COUNT] = {0};
    uint32_t declared_keys = XIAOTAI_LIVE_KEY_CAPS_EXPLICIT;
    xiaotai_live_display_t local_out;
    memset(&local_out, 0, sizeof(local_out));

    xiaotai_err_t err = xiaotai_hal_init();
    if (err != XIAOTAI_OK) goto fail;

    {
        const xiaotai_err_t dec_err = xiaotai_hal_video_decoder_prewarm(XIAOTAI_CODEC_JPEG);
        if (dec_err != XIAOTAI_OK && dec_err != XIAOTAI_ERR_NOT_SUPPORTED) {
            XIAOTAI_LOGW("live_display", "hardware JPEG decoder prewarm failed: err=%d", (int)dec_err);
        }
    }
#ifdef XIAOTAI_VIDEO_PPA
    ppa_ready = prepare_ppa();
#endif

    uint32_t needs = xiaotai_hal_needs();
    display = xiaotai_hal_display(0U);
    touch = xiaotai_hal_touch(0U);
    const bool any_key = discover_keys(keys, &declared_keys);
    local_out.declared_keys = declared_keys;

    if (display) {
        if (!display->open || !display->present) {
            err = XIAOTAI_ERR_NOT_SUPPORTED;
            goto fail;
        }
        const xiaotai_display_desc_t *desc = &display->desc;
        if (desc->width == 0U || desc->height == 0U ||
            desc->pixel != XIAOTAI_PIXEL_RGB565 || desc->rotation > 3U) {
            err = XIAOTAI_ERR_NOT_SUPPORTED;
            goto fail;
        }
        const bool swapped = (desc->rotation == 1U || desc->rotation == 3U);
        const uint16_t native_w = swapped ? desc->height : desc->width;
        const uint16_t native_h = swapped ? desc->width : desc->height;
        if (((desc->flags & XIAOTAI_DISPLAY_EVEN_AREAS) != 0U && (native_w & 1U) != 0U) ||
            ((desc->flags & XIAOTAI_DISPLAY_EVEN_ROWS) != 0U && (native_h & 1U) != 0U)) {
            err = XIAOTAI_ERR_NOT_SUPPORTED;
            goto fail;
        }

        uint32_t rows = desc->transfer_pixels != 0U ? (desc->transfer_pixels / desc->width) : desc->height;
        if (rows > LIVE_DISPLAY_STRIP_ROWS_MAX) rows = LIVE_DISPLAY_STRIP_ROWS_MAX;
        if (rows > desc->height) rows = desc->height;
        const uint32_t strip_even_flag = swapped ? XIAOTAI_DISPLAY_EVEN_AREAS : XIAOTAI_DISPLAY_EVEN_ROWS;
        if ((desc->flags & strip_even_flag) != 0U) rows &= ~1U;
        if (rows == 0U) {
            err = XIAOTAI_ERR_NOT_SUPPORTED;
            goto fail;
        }

        size_t align = strip_alignment(desc->buffer_align);
        if (align == 0U) {
            err = XIAOTAI_ERR_NOT_SUPPORTED;
            goto fail;
        }
#ifdef XIAOTAI_VIDEO_PPA
        if (align < 128U) align = 128U;
#endif

        const size_t strip_pixels = (size_t)desc->width * (size_t)rows;
        if (strip_pixels == 0U || strip_pixels > SIZE_MAX / sizeof(uint16_t)) {
            err = XIAOTAI_ERR_NO_MEM;
            goto fail;
        }
        size_t strip_bytes = strip_pixels * sizeof(uint16_t);
#ifdef XIAOTAI_VIDEO_PPA
        if (strip_bytes > SIZE_MAX - (align - 1U)) {
            err = XIAOTAI_ERR_NO_MEM;
            goto fail;
        }
        strip_bytes = (strip_bytes + (align - 1U)) & ~(align - 1U);
#endif
        const size_t pad = align - 1U;
        if (strip_bytes > SIZE_MAX - pad) {
            err = XIAOTAI_ERR_NO_MEM;
            goto fail;
        }
        const xiaotai_mem_kind_t strip_kind =
            (desc->flags & XIAOTAI_DISPLAY_DMA_BUFFER) != 0U ? XIAOTAI_MEM_DMA : XIAOTAI_MEM_BULK;
        strip_raw = xiaotai_mem_alloc(strip_kind, strip_bytes + pad);
        if (!strip_raw) {
            err = XIAOTAI_ERR_NO_MEM;
            goto fail;
        }
        strip = (uint16_t *)(((uintptr_t)strip_raw + (uintptr_t)pad) & ~(uintptr_t)pad);
        memset(strip, 0, strip_bytes);
        strip_capacity = strip_bytes;
        strip_rows = (uint16_t)rows;

        if (display->open_bound) {
            first_frame_t frame = {.display = display, .strip = strip, .rows = strip_rows};
            err = display->open_bound(display->self, bind_first_frame, &frame);
            if (err == XIAOTAI_OK && !frame.called) {
                err = XIAOTAI_ERR_INVALID_STATE;
                goto fail;
            }
            if (err == XIAOTAI_ERR_NO_MEM || err == XIAOTAI_ERR_INVALID_ARG) goto fail;
            if (err != XIAOTAI_OK) {
                XIAOTAI_LOGE("live_display", "display %s failed: err=%d; continuing without display",
                             frame.called ? "first frame" : "open", (int)err);
                xiaotai_mem_free(strip_raw);
                strip_raw = NULL;
                strip = NULL;
                strip_rows = 0U;
                display = NULL;
                needs &= ~XIAOTAI_NEED_DISPLAY;
            }
            if (!touch && (!display || frame.touch_error != XIAOTAI_OK)) needs &= ~XIAOTAI_NEED_TOUCH;
        } else {
            /* Legacy displays have no rollback contract for a failed first frame. */
            err = display->open(display->self, NULL);
            if (err != XIAOTAI_OK) goto fail;
            err = clear_display_black(display, strip, strip_rows);
            if (err != XIAOTAI_OK) goto fail;
        }
    }

    if (display) {
        const xiaotai_display_desc_t *desc = &display->desc;
        if (display->set_backlight) {
            const xiaotai_err_t light_err = display->set_backlight(display->self, 100U);
            backlight_on = light_err == XIAOTAI_OK;
            if (!backlight_on) {
                XIAOTAI_LOGE("live_display", "set_backlight(100) failed: err=%d; continuing", (int)light_err);
            }
        }

        local_out.width = desc->width;
        local_out.height = desc->height;
        local_out.strip_rows = strip_rows;
        local_out.swap_bytes = (desc->flags & XIAOTAI_DISPLAY_SWAP_BYTES) != 0U;
        local_out.present = live_display_present;
    }

    if (touch) {
        if (!touch->open || !touch->read) {
            err = XIAOTAI_ERR_NOT_SUPPORTED;
            goto fail;
        }
        const xiaotai_err_t touch_err = touch->open(touch->self);
        touch_opened = touch_err == XIAOTAI_OK;
        if (!touch_opened) {
            XIAOTAI_LOGE("live_display", "standalone touch open failed: err=%d; touch disabled", (int)touch_err);
            needs &= ~XIAOTAI_NEED_TOUCH;
        }
    }

    if (any_key) {
        err = prepare_keys(keys, LIVE_KEY_SLOT_COUNT);
        if (err != XIAOTAI_OK) goto fail;
    }

    /* A standalone part owns touch even if its open failed and rolled back.
     * Only boards without that part may use the display's legacy reader. */
    const bool sample_touch = touch ? touch_opened : display && display->read_touch && (needs & XIAOTAI_NEED_TOUCH);
    local_out.no_touch = !sample_touch;
    if (display || sample_touch || any_key) local_out.poll = live_display_poll;

    if (display && !s_display_lock_ready) {
        err = xiaotai_mutex_init(&s_display_lock);
        if (err != XIAOTAI_OK) goto fail;
        s_display_lock_ready = true;
    }
    atomic_store_explicit(&s_present_active, false, memory_order_release);
    s_held_keys = 0U;
    s_delivered_down = false;
    atomic_store_explicit(&s_poll_busy, false, memory_order_release);

    if (sample_touch) {
        atomic_store_explicit(&s_touch_seq, 0U, memory_order_relaxed);
        atomic_store_explicit(&s_touch_err, XIAOTAI_OK, memory_order_relaxed);
        atomic_store_explicit(&s_touch_down, false, memory_order_relaxed);
        atomic_store_explicit(&s_touch_x, 0U, memory_order_relaxed);
        atomic_store_explicit(&s_touch_y, 0U, memory_order_relaxed);
        atomic_store_explicit(&s_touch_stop, false, memory_order_relaxed);
        atomic_store_explicit(&s_touch_running, true, memory_order_release);

        const xiaotai_task_config_t task_cfg = {
            .name = "live_touch",
            .entry = touch ? standalone_touch_sampler_task : legacy_touch_sampler_task,
            .arg = touch ? (void *)touch : (void *)display,
            .stack_bytes = LIVE_TOUCH_STACK_BYTES,
            .stack = XIAOTAI_MEM_INTERNAL,
            .priority = LIVE_TOUCH_TASK_PRIORITY,
            .core = XIAOTAI_CORE_ANY,
        };
        err = xiaotai_task_create(&task_cfg, &s_touch_task);
        if (err != XIAOTAI_OK) {
            atomic_store_explicit(&s_touch_running, false, memory_order_release);
            goto fail;
        }
    }

    s_display = display;
    s_touch = touch_opened ? touch : NULL;
    memcpy(s_keys, keys, sizeof(s_keys));
    s_strip_raw = strip_raw;
    s_strip = strip;
    s_strip_capacity = strip_capacity;
    s_strip_rows = strip_rows;
    s_strip_in_flight = false;
    s_strip_rect = (xiaotai_rect_t){.x = 0U};
#ifdef XIAOTAI_VIDEO_PPA
    s_ppa_ready = ppa_ready;
#endif
    s_available_needs = needs;
    memcpy(&s_display_out, &local_out, sizeof(s_display_out));
    atomic_store_explicit(&s_state, LIVE_STATE_READY, memory_order_release);

    *available_needs = needs;
    memcpy(out, &local_out, sizeof(*out));
    return XIAOTAI_OK;

fail:
    if (touch_opened && touch && touch->close) {
        (void)touch->close(touch->self);
    }
    if (backlight_on && display && display->set_backlight) {
        (void)display->set_backlight(display->self, 0U);
    }
    xiaotai_mem_free(strip_raw);
    s_display = NULL;
    s_touch = NULL;
    memset(s_keys, 0, sizeof(s_keys));
    s_strip_raw = NULL;
    s_strip = NULL;
    s_strip_capacity = 0U;
    s_strip_rows = 0U;
    s_strip_in_flight = false;
    s_strip_rect = (xiaotai_rect_t){.x = 0U};
#ifdef XIAOTAI_VIDEO_PPA
    s_ppa_ready = false;
#endif
    s_available_needs = 0U;
    memset(&s_display_out, 0, sizeof(s_display_out));
    if (s_display_lock_ready) {
        xiaotai_mutex_deinit(&s_display_lock);
        s_display_lock_ready = false;
    }
    atomic_store_explicit(&s_present_active, false, memory_order_relaxed);
    atomic_store_explicit(&s_poll_busy, false, memory_order_relaxed);
    atomic_store_explicit(&s_state, LIVE_STATE_IDLE, memory_order_release);
    return err;
}

#ifdef XIAOTAI_HAL_LIVE_TEST
void xiaotai_hal_live_test_stop(void)
{
    if (s_accel_owner) return;
    atomic_store_explicit(&s_touch_stop, true, memory_order_release);
    while (atomic_load_explicit(&s_touch_running, memory_order_acquire)) {
        xiaotai_task_notify(&s_touch_task);
        xiaotai_delay_ms(1U);
    }
    if (s_touch && s_touch->close) {
        (void)s_touch->close(s_touch->self);
    }
    xiaotai_mem_free(s_strip_raw);
    s_display = NULL;
    s_touch = NULL;
    memset(s_keys, 0, sizeof(s_keys));
    s_strip_raw = NULL;
    s_strip = NULL;
    s_strip_capacity = 0U;
    s_strip_rows = 0U;
    s_strip_in_flight = false;
    s_strip_rect = (xiaotai_rect_t){.x = 0U};
#ifdef XIAOTAI_VIDEO_PPA
    s_ppa_ready = false;
#endif
    s_available_needs = 0U;
    memset(&s_display_out, 0, sizeof(s_display_out));
    if (s_display_lock_ready) {
        xiaotai_mutex_deinit(&s_display_lock);
        s_display_lock_ready = false;
    }
    atomic_store_explicit(&s_present_active, false, memory_order_relaxed);
    atomic_store_explicit(&s_poll_busy, false, memory_order_relaxed);
    atomic_store_explicit(&s_state, LIVE_STATE_IDLE, memory_order_release);
}
#endif
