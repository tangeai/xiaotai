// SPDX-License-Identifier: MIT
#include "xiaotai/terminal/terminal_input.h"

enum { REPEAT_START_MS = 600, REPEAT_MS = 200, HOLD_MS = 1500 };

int xt_volume_step(xt_volume_gesture_t *g, int mask, bool settled, uint32_t now_ms)
{
    /* Disarm immediately on invalid input, rollover or a chord. Even a
     * short chord must be followed by a complete stable release. */
    if (mask < 0 || mask >= 3 || (g->active && mask && g->active != mask)) {
        *g = (xt_volume_gesture_t){0};
        return 0;
    }
    if (!settled) return 0;
    if (!mask) {
        g->active = 0;
        g->armed = true;
        return 0;
    }
    if (!g->armed) return 0;
    if (!g->active) {
        g->active = mask;
        g->repeat_ms = now_ms + REPEAT_START_MS;
    } else {
        if ((int32_t)(now_ms - g->repeat_ms) < 0) return 0;
        g->repeat_ms = now_ms + REPEAT_MS;
    }
    return mask == 1 ? -1 : 1;
}

bool xt_main_press(xt_main_gesture_t *g, int down, bool settled, uint32_t now_ms)
{
    if (down != 0 && down != 1) {
        *g = (xt_main_gesture_t){0};
        return false;
    }
    g->down = down != 0;
    if (!settled) return false;
    if (!down) {
        g->released = true;
        g->pending = false;
        return false;
    }
    if (!g->released) return false;
    g->released = false;
    g->pending = true;
    g->started_ms = now_ms;
    return true;
}

bool xt_main_held(xt_main_gesture_t *g, uint32_t now_ms)
{
    if (!g->down || !g->pending || now_ms - g->started_ms < HOLD_MS) return false;
    g->pending = false;
    return true;
}
