// SPDX-License-Identifier: MIT
#include "companion_video.h"
#include "companion_modes.h"
#include "xiaotai/port/log.h"
#include "xiaotai/port/os.h"
#include <string.h>

#if COMPANION_VIDEO

enum {
    COMPANION_VIDEO_STAT_INTERVAL_US = 2000000U,
};

static bool clear_canvas(companion_video_t *v)
{
    const size_t bytes = (size_t)v->width * (size_t)v->height * 2U;
    if (v->accel.fill && v->pixels_capacity >= bytes) {
        const xiaotai_ui_surface_buffer_t dst = {
            .pixels = v->pixels,
            .stride_bytes = (uint32_t)v->width * 2U,
            .size_bytes = v->pixels_capacity,
            .width = v->width,
            .height = v->height,
            .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
        };
        const xiaotai_ui_surface_rect_t rect = {0U, 0U, v->width, v->height};
        if (v->accel.fill(v->accel_ctx, &dst, &rect, v->background) == XIAOTAI_UI_SURFACE_OK) {
            return true;
        }
    }
    if (!v->background) memset(v->pixels, 0, bytes);
    else {
        for (size_t i = 0; i < bytes / 2U; ++i) v->pixels[i] = v->background;
    }
    return false;
}

static void copy_frame_sw(companion_video_t *v, const xiaotai_live_video_frame_t *f,
                          unsigned rotation, uint32_t w, uint32_t h,
                          uint32_t dx, uint32_t dy, uint32_t dw, uint32_t dh)
{
    const bool sideways = rotation == 90U || rotation == 270U;
    const uint16_t one = 1U;
    const bool host_le = (*(const uint8_t *)&one) != 0U;
    const bool fast_le16 = host_le && !f->swap_bytes &&
                           (((uintptr_t)f->pixels & 1U) == 0U) && ((f->stride_bytes & 1U) == 0U);
    const uint32_t stride16 = f->stride_bytes >> 1U;
    const uint16_t *src16 = fast_le16 ? (const uint16_t *)f->pixels : NULL;

    uint32_t ry = 0U;
    uint32_t err_y = 0U;
    for (uint32_t y = 0U; y < dh; ++y) {
        uint16_t *row = v->pixels + (size_t)(dy + y) * v->width + dx;
        uint32_t rx = 0U;
        uint32_t err_x = 0U;
        if (!sideways) {
            const uint32_t sy = (rotation == 180U) ? (f->height - 1U - ry) : ry;
            if (fast_le16) {
                const uint16_t *srow = src16 + (size_t)sy * stride16;
                if (rotation == 0U) {
                    for (uint32_t x = 0U; x < dw; ++x) {
                        row[x] = srow[rx];
                        err_x += w;
                        while (err_x >= dw) {
                            err_x -= dw;
                            ++rx;
                        }
                    }
                } else {
                    for (uint32_t x = 0U; x < dw; ++x) {
                        row[x] = srow[f->width - 1U - rx];
                        err_x += w;
                        while (err_x >= dw) {
                            err_x -= dw;
                            ++rx;
                        }
                    }
                }
            } else {
                const uint8_t *srow = f->pixels + (size_t)sy * f->stride_bytes;
                for (uint32_t x = 0U; x < dw; ++x) {
                    const uint32_t sx = (rotation == 180U) ? (f->width - 1U - rx) : rx;
                    const uint8_t *p = srow + sx * 2U;
                    row[x] = (uint16_t)(p[f->swap_bytes] | (p[!f->swap_bytes] << 8U));
                    err_x += w;
                    while (err_x >= dw) {
                        err_x -= dw;
                        ++rx;
                    }
                }
            }
        } else {
            const uint32_t sx = (rotation == 270U) ? (f->width - 1U - ry) : ry;
            if (fast_le16) {
                if (rotation == 90U) {
                    for (uint32_t x = 0U; x < dw; ++x) {
                        const uint32_t sy = f->height - 1U - rx;
                        row[x] = src16[(size_t)sy * stride16 + sx];
                        err_x += w;
                        while (err_x >= dw) {
                            err_x -= dw;
                            ++rx;
                        }
                    }
                } else {
                    for (uint32_t x = 0U; x < dw; ++x) {
                        row[x] = src16[(size_t)rx * stride16 + sx];
                        err_x += w;
                        while (err_x >= dw) {
                            err_x -= dw;
                            ++rx;
                        }
                    }
                }
            } else {
                for (uint32_t x = 0U; x < dw; ++x) {
                    const uint32_t sy = (rotation == 90U) ? (f->height - 1U - rx) : rx;
                    const uint8_t *p = f->pixels + (size_t)sy * f->stride_bytes + sx * 2U;
                    row[x] = (uint16_t)(p[f->swap_bytes] | (p[!f->swap_bytes] << 8U));
                    err_x += w;
                    while (err_x >= dw) {
                        err_x -= dw;
                        ++rx;
                    }
                }
            }
        }
        err_y += h;
        while (err_y >= dh) {
            err_y -= dh;
            ++ry;
        }
    }
}

/* Fit the rotated image inside the preallocated canvas. Prefers injected 2D
 * hardware blit when available and falls back cleanly to division-free SW. */
static bool copy_frame(companion_video_t *v, const xiaotai_live_video_frame_t *f, bool direct, bool *used_hw)
{
    if (used_hw) *used_hw = false;
    if (!v || !f || !v->pixels || !f->pixels) return false;
    const unsigned rotation = f->rotation_deg;
    if (!f->sequence || !f->width || !f->height ||
        f->stride_bytes < 2U * f->width || f->size / f->height < f->stride_bytes ||
        rotation > 270U || rotation % 90U) {
        return false;
    }

    const bool sideways = rotation == 90U || rotation == 270U;
    const uint32_t w = sideways ? f->height : f->width;
    const uint32_t h = sideways ? f->width : f->height;
    uint32_t dw = v->width, dh = v->height;
    if (dw * h > dh * w) dw = dh * w / h;
    else dh = dw * h / w;
    if (!dw) dw = 1U;
    if (!dh) dh = 1U;
    /* Keep even placement on real panels so LVGL even-area rounding preserves
     * video_cover() clipping without shifting small unit-test canvases. */
    if (v->width >= 16U && dw >= 2U) dw &= ~1U;
    if (v->height >= 16U && dh >= 2U) dh &= ~1U;
    uint32_t dx = (v->width - dw) / 2U;
    uint32_t dy = (v->height - dh) / 2U;
    if (v->width >= 16U) dx &= ~1U;
    if (v->height >= 16U) dy &= ~1U;

    const bool can_hw = v->accel.blit != NULL && !f->swap_bytes &&
                        (uint64_t)v->pixels_capacity >= (uint64_t)v->width * (uint64_t)v->height * 2ULL &&
                        f->size <= UINT32_MAX;
    const bool geom_changed = !v->borders_cleared ||
                              v->pic_x != (uint16_t)dx || v->pic_y != (uint16_t)dy ||
                              v->pic_w != (uint16_t)dw || v->pic_h != (uint16_t)dh;
    v->pic_x = (uint16_t)dx;
    v->pic_y = (uint16_t)dy;
    v->pic_w = (uint16_t)dw;
    v->pic_h = (uint16_t)dh;
    /* For a direct frame, keep a packed snapshot in the existing canvas.
     * Scale only if LVGL actually needs it. Oversize sources take the
     * ordinary path below, which also fits the fixed allocation. */
    v->original = (xiaotai_live_video_frame_t){0};
    const uint32_t row = 2U * f->width;
    if (direct && row <= v->pixels_capacity / f->height) {
        for (uint32_t y = 0; y < f->height; ++y)
            memcpy((uint8_t *)v->pixels + y * row, f->pixels + (size_t)y * f->stride_bytes, row);
        v->original = *f;
        v->original.pixels = (const uint8_t *)v->pixels;
        v->original.stride_bytes = row;
        v->original.size = row * f->height;
        v->borders_cleared = false;
        return true;
    }
    const bool has_borders = (dw != v->width || dh != v->height);
    /* Always clear at least once before the first frame (even without borders)
     * so hardware fill commits zeroes to external memory instead of relying on
     * CPU calloc cache lines; thereafter re-clear only when letterbox borders
     * exist and geometry changed or CPU previously wrote the canvas. */
    const bool need_clear = !v->borders_cleared ||
                            (has_borders && (geom_changed || (can_hw && v->last_used_sw)));
    if (need_clear) {
        const bool cleared_hw = clear_canvas(v);
        if (!cleared_hw) {
            v->last_used_sw = true;
        }
    }

    bool hw_ok = false;
    if (can_hw) {
        const xiaotai_ui_surface_buffer_t src = {
            .pixels = (void *)f->pixels,
            .stride_bytes = f->stride_bytes,
            .size_bytes = (uint32_t)f->size,
            .width = f->width,
            .height = f->height,
            .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
        };
        const xiaotai_ui_surface_rect_t src_rect = {0U, 0U, f->width, f->height};
        const xiaotai_ui_surface_buffer_t dst = {
            .pixels = v->pixels,
            .stride_bytes = (uint32_t)v->width * 2U,
            .size_bytes = v->pixels_capacity,
            .width = v->width,
            .height = v->height,
            .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_RGB565,
        };
        const xiaotai_ui_surface_rect_t dst_rect = {
            (uint16_t)dx, (uint16_t)dy, (uint16_t)dw, (uint16_t)dh,
        };
        if (v->accel.blit(v->accel_ctx, &src, &src_rect, &dst, &dst_rect,
                          (uint8_t)(rotation / 90U)) == XIAOTAI_UI_SURFACE_OK) {
            hw_ok = true;
        }
    }

    if (!hw_ok) {
        copy_frame_sw(v, f, rotation, w, h, dx, dy, dw, dh);
        v->last_used_sw = true;
    } else {
        v->last_used_sw = false;
    }

    v->borders_cleared = true;
    if (used_hw) *used_hw = hw_ok;
    return true;
}

static void report_video_stats(companion_video_t *v, int64_t now_us, uint32_t scale_us, bool used_hw,
                               bool direct, uint32_t direct_us)
{
    if (v->stat_window_us == 0) {
        v->stat_window_us = now_us;
        if (v->flush_strips) (void)atomic_exchange_explicit(v->flush_strips, 0U, memory_order_relaxed);
        if (v->flush_us_sum) (void)atomic_exchange_explicit(v->flush_us_sum, 0U, memory_order_relaxed);
    }
    ++v->stat_frames;
    if (direct) {
        ++v->stat_direct_frames;
        v->stat_direct_us_sum += direct_us;
    } else if (used_hw) {
        ++v->stat_hw_frames;
        v->stat_hw_us_sum += scale_us;
    } else {
        ++v->stat_sw_frames;
        v->stat_sw_us_sum += scale_us;
    }
    const int64_t elapsed_us = now_us - v->stat_window_us;
    if (elapsed_us < (int64_t)COMPANION_VIDEO_STAT_INTERVAL_US || v->stat_frames == 0U) return;

    const unsigned flush_strips = v->flush_strips
                                      ? atomic_exchange_explicit(v->flush_strips, 0U, memory_order_relaxed)
                                      : 0U;
    const unsigned flush_us_sum = v->flush_us_sum
                                      ? atomic_exchange_explicit(v->flush_us_sum, 0U, memory_order_relaxed)
                                      : 0U;
    const uint64_t ui_fps10 = ((uint64_t)v->stat_frames * 10000000ULL) / (uint64_t)elapsed_us;
    const uint64_t total_scale_us = v->stat_hw_us_sum + v->stat_sw_us_sum;
    const uint32_t scaled = v->stat_hw_frames + v->stat_sw_frames;
    const uint32_t scale_avg_us = scaled ? (uint32_t)(total_scale_us / scaled) : 0U;
    const uint32_t direct_avg = v->stat_direct_frames ? (uint32_t)(v->stat_direct_us_sum / v->stat_direct_frames) : 0U;
    const uint32_t hw_avg_us = v->stat_hw_frames ? (uint32_t)(v->stat_hw_us_sum / v->stat_hw_frames) : 0U;
    const uint32_t sw_avg_us = v->stat_sw_frames ? (uint32_t)(v->stat_sw_us_sum / v->stat_sw_frames) : 0U;
    const uint32_t flush_avg_us = v->stat_frames ? (uint32_t)(flush_us_sum / v->stat_frames) : 0U;

    XIAOTAI_LOGI("companion_vid",
                 "downlink_ui: ui_fps=%lu.%lu scale_avg_us=%lu(hw=%lu/%lu sw=%lu/%lu) "
                 "flush_avg_us=%lu(strips=%u) pic=%ux%u direct=%lu direct_avg_us=%lu",
                 (unsigned long)(ui_fps10 / 10ULL), (unsigned long)(ui_fps10 % 10ULL),
                 (unsigned long)scale_avg_us,
                 (unsigned long)v->stat_hw_frames, (unsigned long)hw_avg_us,
                 (unsigned long)v->stat_sw_frames, (unsigned long)sw_avg_us,
                 (unsigned long)flush_avg_us, flush_strips,
                 (unsigned)v->pic_w, (unsigned)v->pic_h,
                 (unsigned long)v->stat_direct_frames, (unsigned long)direct_avg);

    v->stat_window_us = now_us;
    v->stat_frames = 0U;
    v->stat_direct_frames = 0U;
    v->stat_direct_us_sum = 0U;
    v->stat_hw_frames = 0U;
    v->stat_sw_frames = 0U;
    v->stat_hw_us_sum = 0ULL;
    v->stat_sw_us_sum = 0ULL;
}

bool companion_video_pending(void *ctx)
{
    companion_video_t *v = ctx;
    if (!v || !v->source.acquire || !v->source.release) return false;
    xiaotai_live_video_frame_t frame = {0};
    /* Empty polls and rejected replacements leave the owned picture intact.
     * Only the owner clears it, after fencing the renderer. */
    if (!v->source.acquire(v->source.ctx, v->sequence, &frame)) return false;
    xiaotai_live_video_frame_t picture = frame;
    picture.token = NULL;
    if (v->call) picture.rotation_deg = 90U * v->rotation_steps;
    const int64_t t0 = xiaotai_time_us();
    const bool direct = v->pixels && xiaotai_ui_video_try_present(v->display, &picture, v->background) == XIAOTAI_OK;
    const int64_t t1 = xiaotai_time_us();
    bool used_hw = false;
    const bool copied = copy_frame(v, &picture, direct, &used_hw);
    const int64_t t2 = xiaotai_time_us();
    if (frame.sequence) v->sequence = frame.sequence;
    v->source.release(v->source.ctx, &frame);
    if (copied) {
        v->valid = true;
        report_video_stats(v, t2, t2 > t1 ? (uint32_t)(t2 - t1) : 0U, used_hw, direct,
                           t1 > t0 ? (uint32_t)(t1 - t0) : 0U);
    }
    return copied;
}

bool companion_video_placement(void *ctx, uint16_t area_x, uint16_t area_y,
                               uint16_t area_width, uint16_t area_height,
                               xiaotai_ui_surface_rect_t *picture)
{
    const companion_video_t *v = ctx;
    if (!v || !v->valid || !picture || !v->width || !v->height || !v->pic_w || !v->pic_h ||
        !area_width || !area_height) {
        return false;
    }
    if (area_width == v->width && area_height == v->height) {
        *picture = (xiaotai_ui_surface_rect_t){
            .x = (uint16_t)(area_x + v->pic_x),
            .y = (uint16_t)(area_y + v->pic_y),
            .width = v->pic_w,
            .height = v->pic_h,
        };
        return true;
    }
    const uint32_t px = ((uint32_t)v->pic_x * area_width) / v->width;
    const uint32_t py = ((uint32_t)v->pic_y * area_height) / v->height;
    uint32_t pw = ((uint32_t)v->pic_w * area_width) / v->width;
    uint32_t ph = ((uint32_t)v->pic_h * area_height) / v->height;
    if (!pw) pw = 1U;
    if (!ph) ph = 1U;
    if (px + pw > area_width) pw = area_width - px;
    if (py + ph > area_height) ph = area_height - py;
    *picture = (xiaotai_ui_surface_rect_t){
        .x = (uint16_t)(area_x + px),
        .y = (uint16_t)(area_y + py),
        .width = (uint16_t)pw,
        .height = (uint16_t)ph,
    };
    return pw > 0U && ph > 0U;
}

/* Read only the clipped pixels requested after revocation. The snapshot
 * uses the same clockwise rotation and contain geometry as the scaler. */
static uint16_t snapshot_pixel(const companion_video_t *v, uint32_t x, uint32_t y)
{
    const xiaotai_live_video_frame_t *f = &v->original;
    x -= v->pic_x;
    y -= v->pic_y;
    if (x >= v->pic_w || y >= v->pic_h) return v->background;
    const bool sideways = f->rotation_deg == 90 || f->rotation_deg == 270;
    uint32_t sx = (sideways ? y : x) * f->width / (sideways ? v->pic_h : v->pic_w);
    uint32_t sy = (sideways ? x : y) * f->height / (sideways ? v->pic_w : v->pic_h);
    if (f->rotation_deg >= 180) sx = f->width - 1U - sx;
    if (f->rotation_deg == 90 || f->rotation_deg == 180) sy = f->height - 1U - sy;
    const uint8_t *p = f->pixels + (size_t)sy * f->stride_bytes + 2U * sx;
    return (uint16_t)(p[f->swap_bytes] | (p[!f->swap_bytes] << 8));
}

bool companion_video_paint(void *ctx, const xiaotai_ui_draw_target_t *t,
                           uint16_t x, uint16_t y, uint16_t width, uint16_t height)
{
    const companion_video_t *v = ctx;
    if (!v || !v->valid || !v->pixels || !t || !t->pixels || (uintptr_t)t->pixels % 2U ||
        t->stride % 2U || t->pixel != XIAOTAI_UI_SURFACE_PIXEL_RGB565 ||
        t->stride < t->width * 2U || (uint64_t)t->stride * t->height > SIZE_MAX) return false;
    const uint32_t left = x > t->x ? x : t->x, top = y > t->y ? y : t->y;
    uint32_t right = x + width, bottom = y + height;
    if (right > t->x + (uint32_t)t->width) right = t->x + t->width;
    if (bottom > t->y + (uint32_t)t->height) bottom = t->y + t->height;
    if (left >= right || top >= bottom) return false;
    for (uint32_t j = top; j < bottom; ++j) {
        uint8_t *dst = t->pixels + (size_t)(j - t->y) * t->stride + (left - t->x) * 2U;
        const uint16_t *row = v->pixels + (size_t)((j - y) * v->height / height) * v->width;
        if (!v->original.pixels && width == v->width && !t->swap_bytes) {
            const uint16_t one = 1;
            if (*(const uint8_t *)&one) {
                memcpy(dst, row + (left - x), (right - left) * 2U);
                continue;
            }
        }
        for (uint32_t i = left; i < right; ++i, dst += 2) {
            const uint32_t sx = (i - x) * v->width / width;
            const uint16_t p = v->original.pixels ? snapshot_pixel(v, sx, (j - y) * v->height / height) : row[sx];
            dst[t->swap_bytes] = (uint8_t)p;
            dst[!t->swap_bytes] = (uint8_t)(p >> 8);
        }
    }
    return true;
}
#endif
