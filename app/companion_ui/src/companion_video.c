// SPDX-License-Identifier: MIT
#include "companion_video.h"
#include <string.h>

/* Fit the rotated image inside the preallocated canvas. Decode bytewise
 * because the producer may pad rows and need not align its buffer. */
static bool copy_frame(companion_video_t *v, const xiaotai_live_video_frame_t *f)
{
    const unsigned rotation = v->call ? 90U * v->rotation_steps : f->rotation_deg;
    if (!f->pixels || !f->sequence || !f->width || !f->height ||
        f->stride_bytes < 2U * f->width || f->size / f->height < f->stride_bytes ||
        rotation > 270 || rotation % 90) return false;

    const bool sideways = rotation == 90 || rotation == 270;
    const uint32_t w = sideways ? f->height : f->width;
    const uint32_t h = sideways ? f->width : f->height;
    uint32_t dw = v->width, dh = v->height;
    if (dw * h > dh * w) dw = dh * w / h;
    else dh = dw * h / w;
    if (!dw) dw = 1;
    if (!dh) dh = 1;
    if (dw != v->width || dh != v->height)
        memset(v->pixels, 0, (size_t)v->width * v->height * 2U);
    for (uint32_t y = 0; y < dh; ++y) {
        uint16_t *row = v->pixels + (size_t)((v->height - dh) / 2 + y) * v->width + (v->width - dw) / 2;
        const uint32_t ry = y * h / dh;
        for (uint32_t x = 0; x < dw; ++x) {
            const uint32_t rx = x * w / dw;
            uint32_t sx = sideways ? ry : rx, sy = sideways ? rx : ry;
            if (rotation >= 180) sx = f->width - 1U - sx;
            if (rotation == 90 || rotation == 180) sy = f->height - 1U - sy;
            const uint8_t *p = f->pixels + (size_t)sy * f->stride_bytes + sx * 2U;
            row[x] = (uint16_t)(p[f->swap_bytes] | (p[!f->swap_bytes] << 8));
        }
    }
    return true;
}

bool companion_video_pending(void *ctx)
{
    companion_video_t *v = ctx;
    xiaotai_live_video_frame_t frame = {0};
    /* Empty polls and rejected replacements leave the owned picture intact.
     * Only the owner clears it, after fencing the renderer. */
    if (!v->source.acquire(v->source.ctx, v->sequence, &frame)) return false;
    const bool copied = copy_frame(v, &frame);
    if (copied) v->valid = true;
    if (frame.sequence) v->sequence = frame.sequence;
    v->source.release(v->source.ctx, &frame);
    return copied;
}

bool companion_video_paint(void *ctx, const xiaotai_ui_draw_target_t *t,
                           uint16_t x, uint16_t y, uint16_t width, uint16_t height)
{
    const companion_video_t *v = ctx;
    if (!v->valid || !t->pixels || t->pixel != XIAOTAI_UI_SURFACE_PIXEL_RGB565 ||
        t->stride < t->width * 2U || (uint64_t)t->stride * t->height > SIZE_MAX) return false;
    const uint32_t left = x > t->x ? x : t->x, top = y > t->y ? y : t->y;
    uint32_t right = x + width, bottom = y + height;
    if (right > t->x + (uint32_t)t->width) right = t->x + t->width;
    if (bottom > t->y + (uint32_t)t->height) bottom = t->y + t->height;
    if (left >= right || top >= bottom) return false;
    for (uint32_t j = top; j < bottom; ++j) {
        uint8_t *dst = t->pixels + (size_t)(j - t->y) * t->stride + (left - t->x) * 2U;
        const uint16_t *row = v->pixels + (size_t)((j - y) * v->height / height) * v->width;
        if (width == v->width && !t->swap_bytes) {
            const uint16_t one = 1;
            if (*(const uint8_t *)&one) {
                memcpy(dst, row + (left - x), (right - left) * 2U);
                continue;
            }
        }
        for (uint32_t i = left; i < right; ++i, dst += 2) {
            const uint16_t p = row[(i - x) * v->width / width];
            dst[t->swap_bytes] = (uint8_t)p;
            dst[!t->swap_bytes] = (uint8_t)(p >> 8);
        }
    }
    return true;
}
