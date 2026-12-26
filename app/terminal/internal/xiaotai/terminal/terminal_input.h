// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <stdbool.h>

/* Gesture state is local to a single input consumer, never a call state. */
typedef struct {
    uint32_t repeat_ms;
    int active;
    bool armed;
} xt_volume_gesture_t;

typedef struct {
    uint32_t started_ms;
    bool released, down, pending;
} xt_main_gesture_t;

/* mask = 0 released, 1 decrease, 2 increase, 3 chord, -1 read failure. */
int xt_volume_step(xt_volume_gesture_t *gesture, int mask, bool settled, uint32_t now_ms);
/* down = 0 released, 1 pressed, -1 read failure. Held fires once per press. */
bool xt_main_press(xt_main_gesture_t *gesture, int down, bool settled, uint32_t now_ms);
bool xt_main_held(xt_main_gesture_t *gesture, uint32_t now_ms);
