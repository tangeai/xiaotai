#pragma once
/* Only called by the GUI task, never by GT911 interrupt context. */
#include "lvgl.h"
void air_home_pressed(lv_event_t *event);
bool air_home_remote_tap(void);
void air_menu_recorder(void);
void air_bind_call_key(lv_obj_t *button);
bool air_call_clicked(lv_event_t *event);
bool air_touch_sample_valid(void);
void air_touch_cancel(void);
