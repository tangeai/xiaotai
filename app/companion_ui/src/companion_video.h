// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_types.h"
#include "xiaotai/port/atomic.h"
#include "xiaotai/ui.h"

typedef struct {
    xiaotai_live_video_source_t source;
    xiaotai_ui_surface_accel_t accel;
    void *accel_ctx;
    void *pixels_raw;
    uint16_t *pixels;
    uint32_t pixels_capacity;
    uint16_t width, height, background;
    uint8_t display;
    xiaotai_live_video_frame_t original; /* packed, owned pixels for a later redraw */
    uint16_t pic_x, pic_y, pic_w, pic_h;
    uint32_t sequence;
    bool valid, call;
    bool borders_cleared;
    bool last_used_sw;
    uint8_t rotation_steps;
    int64_t stat_window_us;
    uint32_t stat_frames, stat_direct_frames;
    uint64_t stat_direct_us_sum;
    uint32_t stat_hw_frames;
    uint32_t stat_sw_frames;
    uint64_t stat_hw_us_sum;
    uint64_t stat_sw_us_sum;
    atomic_uint *flush_strips;
    atomic_uint *flush_us_sum;
} companion_video_t;

bool companion_video_pending(void *ctx);
bool companion_video_placement(void *ctx, uint16_t area_x, uint16_t area_y,
                               uint16_t area_width, uint16_t area_height,
                               xiaotai_ui_surface_rect_t *picture);
bool companion_video_paint(void *ctx, const xiaotai_ui_draw_target_t *target,
                           uint16_t x, uint16_t y, uint16_t width, uint16_t height);
