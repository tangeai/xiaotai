#pragma once
#include "lvgl.h"

/* ui_button filters clicks only. Release, press-lost and all scroll /
 * value events must still reach the object and any PTT release handler. */
void air_pointer_sample(int16_t x, int16_t y, bool first, bool in_canvas);
bool air_touch_inside(lv_obj_t *object);
void air_filter_click(lv_event_t *event);
void air_action_context_changed(void);
uint32_t air_action_context(void);
bool air_touch_context_current(void);
