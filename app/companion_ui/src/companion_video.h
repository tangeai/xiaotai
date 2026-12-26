// SPDX-License-Identifier: MIT
#pragma once
#include "xiaotai/live_assembly.h"
#include "xiaotai/ui.h"

typedef struct {
    xiaotai_live_video_source_t source;
    uint16_t *pixels;
    uint16_t width, height;
    uint32_t sequence;
    bool valid, call;
    uint8_t rotation_steps;
} companion_video_t;

bool companion_video_pending(void *ctx);
bool companion_video_paint(void *ctx, const xiaotai_ui_draw_target_t *target,
                           uint16_t x, uint16_t y, uint16_t width, uint16_t height);
