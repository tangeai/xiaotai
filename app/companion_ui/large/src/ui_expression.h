/* SPDX-License-Identifier: MIT */
#ifndef UI_EXPRESSION_H
#define UI_EXPRESSION_H

#include "lvgl.h"
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    UI_EXPRESSION_IDLE = 0,
    UI_EXPRESSION_LISTENING,
    UI_EXPRESSION_THINKING,
    UI_EXPRESSION_SPEAKING,
    UI_EXPRESSION_RESTING,
    UI_EXPRESSION_ERROR
} UiExpressionPhase;

#define UI_EXPRESSION_VARIANT_AUTO 255U
#ifndef UI_EXPRESSION_FRAME_PERIOD_MS
#define UI_EXPRESSION_FRAME_PERIOD_MS 66U
#endif

/* Single instance; all operations belong to the existing LVGL owner thread.
 * The fixed 220x108 native BGRA canvas occupies 95,040 bytes, and is enlarged
 * with its aspect ratio preserved inside width/height. No per-frame allocation.
 * The returned transparent container is non-interactive, so page gestures and
 * clicks can remain owned by the containing UI. Parent deletion detaches it. */
lv_obj_t *ui_expression_create(lv_obj_t *parent, int x, int y, int width, int height);
void ui_expression_destroy(void);
void ui_expression_pause(bool paused);
/* audio_level accepts a real upstream activity value 0..3, not a microphone
 * percentage. Pass zero when no measured playback activity is available.
 * Speaking is a state accent and does not represent synchronized lip motion. */
void ui_expression_set(const char *key, UiExpressionPhase phase,
                       uint8_t audio_level, uint8_t variant);

unsigned ui_expression_count(void);
const char *ui_expression_key_at(unsigned index);
const char *ui_expression_name_at(unsigned index);
unsigned ui_expression_variant_count(const char *key);

#endif
