/* Air UI extensions. This file never starts media. The HM admission
 * gate and workers still arbitrate all hardware and session ownership. */
#include "ui_internal.h"
#include "hm_touch.h"
#include "gesture.h"

/* A release must not start AI if remote viewing ended under the finger.
 * Opening the controls never authorizes a new live connection. */
static uint32_t home_generation;
static bool home_had_view;
static bool viewing(void)
{
    tirtc_ui_remote_state_t state=ui_state.remote.state;
    return state==TIRTC_REMOTE_ACTIVE || state==TIRTC_REMOTE_CONNECTING ||
           state==TIRTC_REMOTE_CLOSING;
}
void air_home_pressed(lv_event_t *event)
{
    (void)event;
    home_had_view=viewing();
    home_generation=ui_state.remote.generation;
}
bool air_home_remote_tap(void)
{
    if(!home_had_view && !viewing())return false;
    if(home_had_view && home_generation && home_generation==ui_state.remote.generation &&
       ui_state.remote.state==TIRTC_REMOTE_ACTIVE) ui_navigate(TIRTC_PAGE_REMOTE);
    home_had_view=false;
    return true;
}

/* LVGL keeps the button when the caller or call phase changes. A release
 * belongs to the session shown on press, never to the next caller. */
static lv_obj_t *call_target;
static uint32_t call_generation;
static uint8_t call_phase;

static void call_pressed(lv_event_t *event)
{
    lv_obj_t *button=lv_event_get_target(event);
    if (lv_event_get_code(event)==LV_EVENT_PRESSED) {
        call_target=button;
        call_generation=ui_state.call_session_id;
        call_phase=ui_state.call_state;
    } else if (button==call_target) {
        call_target=NULL;
    }
}

void air_bind_call_key(lv_obj_t *button)
{
    lv_obj_clear_flag(button,LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(button,call_pressed,LV_EVENT_PRESSED,NULL);
    lv_obj_add_event_cb(button,call_pressed,LV_EVENT_PRESS_LOST,NULL);
    lv_obj_add_event_cb(button,call_pressed,LV_EVENT_DELETE,NULL);
}

bool air_call_clicked(lv_event_t *event)
{
    bool valid=ui_page==TIRTC_PAGE_CALL && call_target==lv_event_get_target(event) &&
               call_generation && call_generation==ui_state.call_session_id &&
               call_phase==ui_state.call_state;
    call_target=NULL;
    return valid;
}

enum { RECORD_HOLD_MS=1500 };
static const char title[]="AI 录音笔  长按";
static bool armed, long_press;
static lv_obj_t *recorder_button;
static uint32_t pressed_at;

static void recorder_touch(lv_event_t *event)
{
    lv_obj_t *button=lv_event_get_target(event);
    lv_event_code_t code=lv_event_get_code(event);
    if (code==LV_EVENT_PRESSED) {
        ui_note_interaction();
        pressed_at=lv_tick_get();
        armed=air_touch_inside(button);
        long_press=false;
    } else if (code==LV_EVENT_PRESS_LOST || code==LV_EVENT_DELETE) {
        armed=false;
        if (code==LV_EVENT_DELETE) recorder_button=NULL;
        else lv_label_set_text(lv_obj_get_child(button,0),title);
    } else if (code==LV_EVENT_PRESSING && armed && !air_touch_context_current()) {
        armed=false;
        if (long_press) lv_label_set_text(lv_obj_get_child(button,0),title);
    } else if (code==LV_EVENT_PRESSING && armed && !long_press &&
               air_touch_sample_valid() && air_touch_inside(button) &&
               lv_tick_elaps(pressed_at)>=RECORD_HOLD_MS) {
        long_press=true;
        lv_label_set_text(lv_obj_get_child(button,0),"松开进入");
    } else if (code==LV_EVENT_RELEASED && armed) {
        /* CLICKED may be filtered if a view or call interrupted the hold. */
        if (long_press) lv_label_set_text(lv_obj_get_child(button,0),title);
        if (!air_touch_context_current() || !air_touch_inside(button)) armed=false;
    } else if (code==LV_EVENT_CLICKED && armed) {
        armed=false;
        if (ui_page!=TIRTC_PAGE_MENU) return;
        /* A delayed release cannot complete a hold after the last valid sample. */
        if (!long_press) {
            ui_notice("长按 1.5 秒进入录音笔");
            return;
        }
        if (ui_state.ai_active || ui_state.room.connected) {
            ui_notice("请先结束通话或对讲");
            return;
        }
        tirtc_ui_recorder_hold(TIRTC_PAGE_MENU);
    }
}

void air_menu_recorder(void)
{
    armed=false;
    lv_obj_t *button=ui_button(ui_screen,title,164,46,148,37,NULL,0);
    recorder_button=button;
    lv_obj_set_style_bg_color(button,lv_color_hex(0x493038),0);
    lv_obj_clear_flag(button,LV_OBJ_FLAG_PRESS_LOCK);
    lv_obj_add_event_cb(button,recorder_touch,LV_EVENT_ALL,NULL);
}

void air_touch_cancel(void)
{
    call_target=NULL;
    if (armed && recorder_button && ui_page==TIRTC_PAGE_MENU)
        lv_label_set_text(lv_obj_get_child(recorder_button,0),title);
    armed=false;
    if (ui_page==TIRTC_PAGE_ROOM) ui_pages_cancel_ptt();
    /* A missing GT911 release must not synthesize a click or start a
     * recording. Reset only the active pointer, outside an ISR. */
    lv_indev_t *active=lv_indev_get_act();
    if (active) lv_indev_reset(active,NULL);
}
