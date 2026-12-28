/* SPDX-License-Identifier: MIT
 * XiaoTai visual vocabulary and interaction reference:
 * tangeai/xiaotai-lierda a860a285 and tangeai/xiaotai-esp32 26a1ebed.
 * Panel layout/interaction is independent; the procedural face engine retains
 * its official MIT source attribution in third_party/xiaotai-face-source.json.
 * See third_party/ui-notices.md. LVGL is owned by this single thread.
 */
#define _POSIX_C_SOURCE 200809L
#include "panel_state.h"
#include "panel_private.h"
#include "directory.h"
#include "call_icons.h"
#include "companion_modes.h"
#include "companion_ota.h"
#include "render_context.h"
#include "companion_actions.h"
#include "companion_room.h"
#include "companion_room_input.h"
#include "companion_ui.h"
#include "ui_platform.h"
#include "ui_fonts.h"
#include "ui_caption.h"
#include "ui_expression.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <math.h>

#define BG 0x06151D
#define TEXT 0xF0FAFF
#define MUTED 0x86A8BA
#define ACCENT 0x6DDCF2
#define SURFACE 0x0D2B3B
#define BUTTON 0x10516F
#define DANGER 0xAE3947
#define ACCEPT 0x0C8FBA
#define LINE 0x246079
#define PAGE_W lv_display_get_horizontal_resolution(NULL)
#define PAGE_H lv_display_get_vertical_resolution(NULL)
#define HEADER_HEIGHT 82
#define CALL_CONTROLS_HEIGHT 126
#define CALL_CONTROLS_TOP (PAGE_H - CALL_CONTROLS_HEIGHT)
#define APP_VIDEO_WIDTH PAGE_W
#define APP_VIDEO_HEIGHT (CALL_CONTROLS_TOP - HEADER_HEIGHT)
#define APP_VIDEO_BYTES ((size_t)APP_VIDEO_WIDTH * APP_VIDEO_HEIGHT * sizeof(uint32_t))

int app_ui_video_area(uint16_t *width, uint16_t *height)
{
    if (!width || !height || !*width || *height <= HEADER_HEIGHT + CALL_CONTROLS_HEIGHT)
        return -EINVAL;
    *height -= HEADER_HEIGHT + CALL_CONTROLS_HEIGHT;
    return 0;
}

#define VIDEO_UI_POLL_MS 20u

typedef enum { HOME, CONTACTS, CONTACT, WIFI, WIFI_EDIT, BIND, CALL,
               ROOM, ROOM_FORM, SETTINGS, ALGORITHMS, CLOCK, MENU, EXPRESSIONS, STATUS,
               SOUND_MONITOR, VIDEO_MONITOR, VIDEO_ALARM, WECHAT_GUIDE, PAGE_COUNT } Page;
typedef struct {
    AppUiSnapshot app;
    AppNetworkSnapshot net;
    AppRecognitionSnapshot recognition;
    AppWakewordSnapshot wakeword;
    AppUiContact selected;
    AppWifiAccessPoint wifi_ap, shown_current_ap;
    AppUiContact contacts[APP_UI_CONTACTS_MAX], shown_contacts[APP_UI_CONTACTS_MAX];
    AppWifiAccessPoint shown_aps[APP_WIFI_MAX_APS];
    int shown_contact_count;
    uint64_t shown_contact_epoch, shown_book;
    size_t shown_ap_count;
    Page page, return_page;
    unsigned preview_index;
    int preview_variant;
    uint64_t ota_generation, ota_revision;
    uint8_t ota_action;
    bool room_password_step;
    lv_obj_t *room_open;
    bool manual_ssid, room_create, room_switch, ptt;
    bool contacts_dirty, aps_dirty, room_dirty;
    uint64_t last_snapshot, ptt_generation, ptt_retry_at, notice_until;
    int last_second, call_layout_state;
    uint64_t call_generation;
    AppUiSession call_session;
    XtActionScope call_scope,ring_shown[APP_UI_INCOMING_MAX];
    unsigned ring_count;
    uint8_t ring_dir[APP_UI_INCOMING_MAX];
    uint64_t room_action_generation;
    char room_action_code[7];
    bool room_context_bound;
    int room_member_page;
    lv_obj_t *room_member_name[3], *room_member_state[3], *room_member_row[3];
    lv_obj_t *room_count, *room_page_label, *room_previous, *room_next, *room_refresh, *room_connect;
    lv_obj_t *room_leave, *room_change;
    lv_obj_t *room_leave_sheet, *room_form_submit;
    int swipe_target, header_wifi_key;
    bool swipe_pending, drag_consumed;
    lv_area_t ended_button;
    bool waiting_for_exit;
    uint64_t guard_until;
    bool ai_active, ai_was_connected, ai_ready_seen, ai_had_text;
    uint64_t ai_ready_until, ai_epoch, header_ai_started;
    lv_point_t press_origin;
    lv_obj_t *screen, *status, *clock, *toast, *body, *message, *detail;
    lv_obj_t *clock_large, *clock_date, *header_wifi, *expression, *expression_title, *expression_variant_button;
    lv_obj_t *header_ai, *home_monitor, *recognition_view, *recognition_text;
    lv_obj_t *recognition_toggle, *recognition_speech, *recognition_state, *recognition_tags;
    lv_obj_t *recognition_alert, *recognition_alert_title, *recognition_ack, *recognition_caption;
    lv_obj_t *recognition_updated, *recognition_speech_status, *recognition_replay, *recognition_cooldown;
    lv_obj_t *recognition_sheet, *recognition_options[3], *recognition_note, *recognition_speech_note;
    lv_obj_t *vision_toggle, *vision_status, *vision_flame, *vision_fall;
    lv_obj_t *vision_alarm_name, *vision_alarm_state, *vision_alarm_enable, *vision_alarm_disable;
    AppUiContact vision_alarm_selected;
    uint64_t vision_alarm_selection_epoch;
    uint64_t recognition_shown_revision, recognition_shown_second;
    int recognition_icon_key, header_ai_key, recognition_net, recognition_error;
    unsigned recognition_cooldown_draft;
    Page recognition_return;
    uint64_t monitor_result_hash, monitor_ack_hash, monitor_binding_epoch, monitor_updated_ms;
    bool monitor_has_result, monitor_alarm, monitor_uncertain;
    uint64_t monitor_replay_revision;
    uint16_t monitor_replay_row;
    char monitor_summary[36864], monitor_tags[1024];
    lv_obj_t *hero_status, *caption, *subtitle_view;
    lv_obj_t *home_end;
    lv_obj_t *ssid, *password, *keyboard, *show_password, *security;
    lv_obj_t *bind_code, *bind_expiry, *volume_label, *brightness_label;
    lv_obj_t *volume_slider, *brightness_slider, *ptt_button;
    lv_obj_t *wakeword_levels[4], *wakeword_note;
    lv_obj_t *call_accept, *call_reject, *call_hangup, *call_camera, *call_microphone;
    lv_obj_t *video_view, *video_canvas, *video_placeholder;
    uint8_t *video_pixels;
    uint64_t video_sequence, video_poll_at;
    bool video_redraw_pending;
    lv_obj_t *wifi_status, *wifi_scan, *wifi_current_icon, *wifi_empty;
    lv_obj_t *wifi_forget_sheet, *wifi_forget_note, *wifi_confirm, *wifi_cancel;
    bool wifi_disconnect_warned, wifi_forget_pending;
    char wifi_requested_ssid[APP_WIFI_SSID_BYTES+1];
    AppWifiSecurity wifi_requested_security;
    uint64_t wifi_forget_generation;
    int wifi_current_icon_key;
    char notice[160], subtitle_text[640], expression_shown_key[32];
    int expression_shown_variant;
} Ui;
static Ui u;

static void render(Page page);
static void refresh(bool force);
static void stop_ptt(void);
static int room_target(uint64_t generation,uint8_t action);
static int current_wifi_icon_key(void);
static void process_home_swipe(void);
static void release_call_video(void);
static void refresh_recognition(bool force);
static int recognition_icon_key(void);
static void refresh_ai_vision(void);
static void refresh_room(void);
enum { END_GUARD_MS = 320 };
static void remember_end(lv_event_t *e)
{
    lv_obj_get_coords(lv_event_get_current_target(e),&u.ended_button);
    u.waiting_for_exit=true;
}
static void input_guard(lv_event_t *e)
{
    lv_event_code_t code=lv_event_get_code(e);
    lv_indev_t *in=lv_indev_get_act();lv_point_t point={0,0};
    if(in)lv_indev_get_point(in,&point);
    if(code==LV_EVENT_PRESSED){
        u.press_origin=point;u.drag_consumed=false;
        uint64_t now=ui_platform_millis();
        if(in && u.app.session==APP_UI_IDLE && now<u.guard_until &&
           point.x>=u.ended_button.x1 && point.x<=u.ended_button.x2 &&
           point.y>=u.ended_button.y1 && point.y<=u.ended_button.y2){
            u.guard_until=now+END_GUARD_MS;
            lv_indev_wait_release(in);
            lv_event_stop_processing(e);
        }
    }
    else if(code==LV_EVENT_PRESSING && in &&
            (abs(point.x-u.press_origin.x)>18 || abs(point.y-u.press_origin.y)>18))u.drag_consumed=true;
    else if(code==LV_EVENT_GESTURE){u.drag_consumed=true;if(in)lv_indev_wait_release(in);}
    else if(code==LV_EVENT_CLICKED && u.drag_consumed){lv_event_stop_processing(e);lv_event_stop_bubbling(e);}
}


static void copy_text(char *dst, size_t n, const char *src)
{
    if (!n) return;
    if (!src) src = "";
    size_t len = strlen(src);
    if (len >= n) {
        len = n - 1;
        while (len && (((unsigned char)src[len] & 0xc0) == 0x80)) --len;
    }
    memcpy(dst, src, len); dst[len] = 0;
}
static void erase_secret(void *ptr, size_t n)
{ volatile unsigned char *p = ptr; while (n--) *p++ = 0; }
static void clear_password(void)
{
    if(!u.password)return;
    const char *value=lv_textarea_get_text(u.password);
    if(value)erase_secret((void *)value,strlen(value));
    lv_textarea_set_text(u.password,"");
}
static lv_color_t color(uint32_t hex) { return lv_color_hex(hex); }
static void geometry(lv_obj_t *o, int x, int y, int w, int h)
{ lv_obj_set_align(o,LV_ALIGN_TOP_LEFT);lv_obj_set_pos(o, x, y); lv_obj_set_size(o, w, h); }
static void style_box(lv_obj_t *o, uint32_t bg, int radius)
{
    lv_obj_set_style_bg_color(o, color(bg), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(o, bg==BG?0:1, 0);
    lv_obj_set_style_border_color(o, color(LINE), 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_pad_all(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
}
static lv_obj_t *panel(lv_obj_t *parent, int x, int y, int w, int h, uint32_t bg)
{
    lv_obj_t *o = lv_obj_create(parent);
    geometry(o, x, y, w, h); style_box(o, bg, 20);
    lv_obj_clear_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}
static lv_obj_t *label(lv_obj_t *parent, const char *s, int x, int y,
                       int w, int h, const lv_font_t *font, uint32_t fg)
{
    lv_obj_t *o = lv_label_create(parent);
    geometry(o, x, y, w, h);
    lv_obj_set_style_text_font(o, font, 0);
    lv_obj_set_style_text_color(o, color(fg), 0);
    lv_obj_set_style_text_line_space(o, 5, 0);
    lv_label_set_long_mode(o, LV_LABEL_LONG_WRAP);
    lv_label_set_text(o, s ? s : "");
    return o;
}
static void centered(lv_obj_t *o) { lv_obj_set_style_text_align(o, LV_TEXT_ALIGN_CENTER, 0); }
static void text_if_changed(lv_obj_t *o, const char *s)
{ if (o && strcmp(lv_label_get_text(o), s ? s : "")) lv_label_set_text(o, s ? s : ""); }
static lv_obj_t *button(lv_obj_t *parent, const char *s, int x, int y,
                        int w, int h, uint32_t bg, lv_event_cb_t cb, intptr_t data)
{
    lv_obj_t *o = lv_btn_create(parent);
    geometry(o, x, y, w, h); style_box(o, bg, 18);
    lv_obj_set_style_bg_color(o, color(0x18759B), LV_STATE_PRESSED);
    lv_obj_set_style_outline_width(o, 2, LV_STATE_FOCUSED);
    lv_obj_set_style_outline_color(o, color(ACCENT), LV_STATE_FOCUSED);
    lv_obj_t *t = label(o, s, 8, 0, w-16, 34, &ui_font_24, TEXT);
    centered(t); lv_obj_center(t);
    lv_obj_clear_flag(o,LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(o,input_guard,LV_EVENT_ALL,NULL);
    if (cb) lv_obj_add_event_cb(o, cb, LV_EVENT_CLICKED, (void *)data);
    return o;
}
/* LVGL setters can invalidate even when their input
 * already matches, so keep unchanged UI state out of the drawing pipeline. */
static void visible(lv_obj_t *o, bool yes)
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN) == !yes) return;
    if (yes) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
}
static void enabled(lv_obj_t *o, bool yes)
{
    if (!o) return;
    if (lv_obj_has_state(o, LV_STATE_DISABLED) == yes) {
        if (yes) lv_obj_clear_state(o, LV_STATE_DISABLED);
        else lv_obj_add_state(o, LV_STATE_DISABLED);
    }
    lv_opa_t opa = yes ? LV_OPA_COVER : LV_OPA_40;
    if (lv_obj_get_style_opa(o, LV_PART_MAIN) != opa)
        lv_obj_set_style_opa(o, opa, 0);
}
static void notify(const char *message)
{
    copy_text(u.notice, sizeof(u.notice), message);
    u.notice_until = ui_platform_millis() + 3500;
    if (u.toast) { text_if_changed(u.toast, u.notice); visible(u.toast, true); }
}
static int report(int rc)
{
    if (rc<0) notify(rc==-EAGAIN?"设备忙，请稍后重试":"操作未受理，请检查连接状态");
    return rc;
}
static int submit(uint8_t action,uint64_t generation,uint16_t value,uint8_t setting)
{
    int rc=companion_post_action(action,generation,value,setting,NULL);
    return report(!rc?0:rc==XIAOTAI_ERR_BUSY?-EAGAIN:-EINVAL);
}
static int arm_alarm(int index,uint64_t epoch)
{
    return panel_arm_alarm(index,epoch,u.app.live.contacts_generation);
}
static int submit_room(const char *id,const char *secret)
{
    if (strlen(secret)>XIAOTAI_UI_ROOM_PASSWORD_DIGITS || strlen(id)>XIAOTAI_UI_ROOM_CODE_DIGITS)
        return report(-EINVAL);
    const uint8_t action=!u.room_create?XIAOTAI_UI_ROOM_JOIN_INVITE:
        secret[0]?XIAOTAI_UI_ROOM_CREATE_PROTECTED:XIAOTAI_UI_ROOM_CREATE_OPEN;
    xiaotai_ui_room_invite_t invite={0};
    copy_text(invite.code,sizeof(invite.code),id);
    copy_text(invite.password,sizeof(invite.password),secret);
    int rc;
    if (u.room_switch) {
        rc=panel_change_assignment(u.room_action_generation,u.room_action_code,&invite);
    } else {
        int result=companion_post_action(action,0,0,0,&invite);
        rc=!result?0:result==XIAOTAI_ERR_BUSY?-EAGAIN:-EINVAL;
    }
    companion_wipe(&invite,sizeof(invite));
    return report(rc);
}
static int scan_networks(void)
{
    return panel_provision(UI_WIFI_SCAN,NULL,APP_WIFI_OPEN,false,NULL,0);
}
static bool pointer_busy(void)
{
    lv_indev_t *in = lv_indev_get_next(NULL);
    while (in) { if (lv_indev_get_state(in) == LV_INDEV_STATE_PRESSED) return true; in=lv_indev_get_next(in); }
    return false;
}
static void release_held_pointer(void)
{
    for(lv_indev_t *in=lv_indev_get_next(NULL);in;in=lv_indev_get_next(in))
        if(lv_indev_get_type(in)==LV_INDEV_TYPE_POINTER && lv_indev_get_state(in)==LV_INDEV_STATE_PRESSED)lv_indev_wait_release(in);
}
static bool same_action_scope(const XtActionScope *a,const XtActionScope *b)
{
    return a->runtime_epoch==b->runtime_epoch && a->generation==b->generation &&
        a->ticket_generation==b->ticket_generation && a->media_generation==b->media_generation &&
        a->kind==b->kind && a->pending==b->pending &&
        !strncmp(a->session_id,b->session_id,sizeof(a->session_id));
}
static void navigate_cb(lv_event_t *e)
{
    Page page=(Page)(intptr_t)lv_event_get_user_data(e);
    if(u.page==CALL)return;
    if(page==SOUND_MONITOR && u.page!=SOUND_MONITOR)
        u.recognition_return=(u.page==HOME || u.page==CLOCK)?u.page:MENU;
    if(page==WIFI)scan_networks();
    render(page);
}
static void back_cb(lv_event_t *e)
{ (void)e; render(u.page==VIDEO_ALARM?VIDEO_MONITOR:u.page==SOUND_MONITOR?u.recognition_return:u.page==WIFI_EDIT?WIFI:u.page==CONTACT?CONTACTS:u.page==ROOM_FORM?ROOM:(u.page==MENU || u.page==WECHAT_GUIDE)?HOME:MENU); }
static void ai_vision_cb(lv_event_t *e)
{
    (void)e;
    /* Hidden buttons can still receive programmatic/stale events. Admission
     * is repeated here and at the application boundary with a scoped action. */
    if(u.app.session!=APP_UI_AI || !u.app.connected)return;
    report(panel_ai_camera(&u.app.action_scope,!u.app.ai_vision_enabled));
}
static void icon_draw(lv_event_t *event)
{
    int kind=(int)(intptr_t)lv_event_get_user_data(event);lv_obj_t *obj=lv_event_get_target(event);
    lv_layer_t *ctx=lv_event_get_layer(event);lv_area_t r;lv_obj_get_coords(obj,&r);
    lv_draw_line_dsc_t line;lv_draw_line_dsc_init(&line);line.color=color(ACCENT);line.width=3;line.round_start=line.round_end=1;
    if(kind==0){
        int state=u.header_ai_key;
        /* Only the existing AI letters breathe while enabled; keep the frame
         * and dark background steady so the original visual style is retained. */
        line.color=color(state==2?ACCENT:state==3?0xF6C36B:MUTED);
        int x0=r.x1+9,x1=r.x1+48,y0=r.y1+9,y1=r.y1+48;lv_point_t a,b;line.width=2;
        for(int i=0;i<4;i++){
            int x=(i&1)?x1:x0,y=(i&2)?y1:y0;a=(lv_point_t){x,y};b=(lv_point_t){x+((i&1)?-8:8),y};draw_segment(ctx,&line,a,b);
            b=(lv_point_t){x,y+((i&2)?-8:8)};draw_segment(ctx,&line,a,b);
        }
    }else if(kind==1){
        int key=current_wifi_icon_key();unsigned level=key<0?0u:(unsigned)key&3u;
        lv_draw_arc_dsc_t arc;lv_draw_arc_dsc_init(&arc);arc.width=3;arc.rounded=1;lv_point_t c={r.x1+28,r.y1+38};
        for(int i=0;i<3;i++){arc.color=color(!u.net.has_ip?0x3C5C6D:key<0?MUTED:level>=(unsigned)(3-i)?ACCENT:0x315367);draw_arc(ctx,&arc,c,(uint16_t)(20-i*6),225,315);}
        lv_draw_rect_dsc_t dot;lv_draw_rect_dsc_init(&dot);dot.bg_opa=LV_OPA_COVER;dot.bg_color=color(u.net.has_ip?ACCENT:MUTED);dot.radius=LV_RADIUS_CIRCLE;
        lv_area_t d={c.x-2,c.y-2,c.x+2,c.y+2};lv_draw_rect(ctx,&dot,&d);
        if(!u.net.has_ip){lv_point_t a={r.x1+13,r.y1+14},b={r.x1+43,r.y1+44};line.color=color(MUTED);line.width=2;draw_segment(ctx,&line,a,b);}
    }else if(kind==2){
        draw_handset(ctx,r,line);
    }else if(kind==3){
        lv_draw_rect_dsc_t dot;lv_draw_rect_dsc_init(&dot);dot.bg_opa=LV_OPA_COVER;dot.bg_color=color(ACCENT);dot.radius=LV_RADIUS_CIRCLE;
        for(int i=0;i<3;i++){lv_area_t d={r.x1+20+i*14,r.y1+34,r.x1+25+i*14,r.y1+39};lv_draw_rect(ctx,&dot,&d);}
    }else if(kind==5){
        int key=recognition_icon_key();line.color=color(key==3?0xF0A3AF:key==2?0xF6C36B:key==1?0x7FE2B2:ACCENT);line.width=3;
        static const int heights[]={10,22,34,22,10};
        for(int i=0;i<5;i++){int x=r.x1+23+i*9,h=heights[i];lv_point_t a={x,r.y1+30-h/2},b={x,r.y1+30+h/2};draw_segment(ctx,&line,a,b);}
    }else{
        lv_draw_rect_dsc_t robot;lv_draw_rect_dsc_init(&robot);robot.bg_opa=LV_OPA_COVER;robot.bg_color=color(ACCENT);robot.radius=7;
        lv_area_t b={r.x1+5,r.y1+8,r.x1+29,r.y1+32};lv_draw_rect(ctx,&robot,&b);robot.bg_color=color(BG);robot.radius=2;
        for(int i=0;i<2;i++){lv_area_t eye={r.x1+11+i*10,r.y1+15,r.x1+14+i*10,r.y1+23};lv_draw_rect(ctx,&robot,&eye);}
    }
}
static lv_obj_t *icon_button(lv_obj_t *parent,int kind,int x,int y,int w,int h,uint32_t bg,lv_event_cb_t cb,intptr_t value)
{
    lv_obj_t *o=lv_btn_create(parent);geometry(o,x,y,w,h);style_box(o,bg,kind==2?LV_RADIUS_CIRCLE:18);
    if(bg==BG){lv_obj_set_style_bg_opa(o,LV_OPA_TRANSP,0);lv_obj_set_style_border_width(o,0,0);}
    lv_obj_set_style_bg_color(o,color(0x155371),LV_STATE_PRESSED);
    lv_obj_clear_flag(o,LV_OBJ_FLAG_GESTURE_BUBBLE);lv_obj_add_event_cb(o,input_guard,LV_EVENT_ALL,NULL);
    lv_obj_add_event_cb(o,icon_draw,LV_EVENT_DRAW_MAIN,(void *)(intptr_t)kind);
    if(cb)lv_obj_add_event_cb(o,cb,LV_EVENT_CLICKED,(void *)value);
    return o;
}
static void header(const char *title, bool back)
{
    lv_obj_t *bar=panel(u.screen,0,0,PAGE_W,HEADER_HEIGHT,0x071D28);lv_obj_set_style_radius(bar,0,0);lv_obj_set_style_border_width(bar,0,0);
    /* The AI shortcut is absent until connected; its empty header space must
     * not become a home-page swipe target. */
    lv_obj_clear_flag(bar,LV_OBJ_FLAG_GESTURE_BUBBLE);
    if(back){
        bool room_back=u.page==ROOM || u.page==ROOM_FORM;
        lv_obj_t *b=button(u.screen,"返回",18,15,84,52,BG,room_back?NULL:back_cb,0);
        /* Neutral room navigation must not be lost if the connection scope
         * changes before release. render() consumes the held physical press. */
        if(room_back)lv_obj_add_event_cb(b,back_cb,LV_EVENT_PRESSED,NULL);
    }
    else{lv_obj_t *mark=lv_obj_create(u.screen);lv_obj_remove_style_all(mark);geometry(mark,22,20,36,40);lv_obj_clear_flag(mark,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);lv_obj_add_event_cb(mark,icon_draw,LV_EVENT_DRAW_MAIN,(void *)4);}
    label(u.screen,title,back?116:68,23,back?332:362,42,&ui_font_28,TEXT);
    lv_obj_t *ai=icon_button(u.screen,0,480,12,58,58,BG,ai_vision_cb,0);u.header_ai=ai;u.header_ai_key=-1;
    lv_obj_t *t=label(ai,"AI",11,15,36,28,&ui_font_24,ACCENT);centered(t);lv_obj_clear_flag(t,LV_OBJ_FLAG_CLICKABLE);
    u.clock=label(u.screen,"--:--",544,24,106,38,&ui_font_28,MUTED);lv_obj_set_style_text_align(u.clock,LV_TEXT_ALIGN_RIGHT,0);
    bool home=u.page==HOME || u.page==CLOCK;
    u.header_wifi=icon_button(u.screen,1,656,13,56,56,BG,home?navigate_cb:NULL,WIFI);u.header_wifi_key=-99;
    if(!home)lv_obj_clear_flag(u.header_wifi,LV_OBJ_FLAG_CLICKABLE);
    refresh_ai_vision();
}
static const char *phase_text(void)
{
    switch(u.app.phase) {
    case APP_UI_STARTING:return "设备启动中";
    case APP_UI_OFFLINE:return u.net.has_ip?"服务未连接":"网络未连接";
    case APP_UI_TIME_SYNC:return "正在同步时间";
    case APP_UI_CONNECTING:return "正在连接服务";
    case APP_UI_BINDING:return "等待绑定设备";
    case APP_UI_ONLINE:return "设备在线";
    default:return u.net.has_ip?"服务暂不可用":"需要检查设备状态";
    }
}
static const char wifi_wrong_key_error[]="Wi-Fi authentication failed; restoring previous network";
static const char wifi_wrong_key_text[]="密码错误";
static const char *network_message(bool show_error)
{
    /* Translate only the network service's fixed diagnostics. Never render
     * unbounded technical/English backend text into a touch-screen status row. */
    static const struct { const char *source, *display; } messages[]={
        {"A connection attempt is already running","正在连接网络，请稍候"},
        {"Wait for the connection attempt to finish","请等待当前连接完成"},
        {"Unable to prepare Wi-Fi credentials","无法配置网络密码，请重新输入"},
        {"Unable to read existing networks","无法读取网络配置，请稍后重试"},
        {"Unable to create Wi-Fi network","无法创建网络配置，请稍后重试"},
        {"Wi-Fi configuration failed; restoring previous network","上次网络配置失败"},
        {"Multiple Wi-Fi DHCP clients; restoring previous network","上次连接失败，网络服务冲突"},
        {"DHCP safe process signals unavailable; restoring previous network","上次连接失败，网络服务不可用"},
        {"Unable to renew the existing DHCP client; restoring previous network","上次连接未能更新网络地址"},
        {"Connected, but settings could not be saved; retry before reboot","已连接，但配置保存失败，请重试"},
        {"Saved Wi-Fi profile is unavailable or invalid","保存的网络配置不可用，请重新连接"},
        {"Saved Wi-Fi profile could not be applied; select a network to retry","无法使用保存的网络，请选择网络重试"},
        {"Unable to confirm a fresh IP lease; select a network to retry","未能确认新的网络地址，请选择网络重试"},
        {wifi_wrong_key_error,wifi_wrong_key_text},
        {"No IP address received; restoring previous network","上次连接未获取网络地址"},
        {"Connection timed out; restoring previous network","上次连接超时"},
        {"Waiting for the system Wi-Fi service","正在等待系统 Wi-Fi 服务"},
        {"Unable to disconnect Wi-Fi","断开网络失败，请稍后重试"},
        {"Unable to disconnect ignored Wi-Fi; will retry","未能断开已忘记的网络，将自动重试"},
        {"Wi-Fi network forgotten","已忘记此网络"},
        {"Wi-Fi changed; confirm the current network again","当前网络已切换，请重新确认"},
        {"Wi-Fi in use; finish the current operation and retry","网络正在使用，请稍后重试"},
        {"Wi-Fi removal incomplete; retry to finish","连接记录未完全清除，请重试"},
        {"Wi-Fi settings could not be removed; retry","未能删除连接记录，请重试"},
        {"Wi-Fi scan could not be started","无法开始扫描，请稍后重试"},
        {"Wi-Fi scan results unavailable","无法读取扫描结果，请重新扫描"},
        {"Wi-Fi scan timed out","扫描超时，请重新扫描"},
        {"Restoring previous network","正在恢复原网络"},
        {"Retrying previous network recovery","正在恢复原网络"},
        {"Previous Wi-Fi associated; waiting for a fresh IP lease","正在为原网络获取地址"},
        {"Unable to restore the previous network; select a Wi-Fi network to retry","未能恢复原网络，请选择网络重试"},
        {"Previous network restored","已恢复原网络"},
        {"Connected to Wi-Fi; waiting for an IP address","已连接 Wi-Fi，正在获取网络地址"},
        {"Waiting for an IP address","正在获取网络地址"},
        {"Wi-Fi control unavailable","Wi-Fi 服务暂不可用"},
        {"Wi-Fi ready","请选择下方 Wi-Fi 网络"},
        {"Scan complete","扫描完成，请选择网络"},
        {"Scanning","正在扫描附近网络"},
        {"Connecting","正在连接网络"},
        {"Changing network","正在切换网络"},
        {"Disconnected","请选择下方 Wi-Fi 网络"},
        {"Connected","网络已连接"}
    };
    const char *value=show_error?u.net.error:u.net.status;
    for(size_t i=0;i<sizeof(messages)/sizeof(messages[0]);i++)
        if(!strcmp(value,messages[i].source))return messages[i].display;
    if(show_error)return u.net.has_ip?"网络已连接，部分操作未成功":"网络连接失败，请检查后重试";
    if(u.net.connecting)return "正在连接网络";
    if(u.net.scanning)return "正在扫描附近网络";
    if(u.net.state==APP_NETWORK_STARTING)return "正在准备 Wi-Fi 服务";
    if(u.net.state==APP_NETWORK_STOPPED)return "Wi-Fi 服务已停止";
    return "请选择下方 Wi-Fi 网络";
}
static void ai_cb(lv_event_t *e)
{
    (void)e;
    if (u.app.session == APP_UI_AI) {
        if (!report(panel_interrupt(&u.app.action_scope))) notify("已请求打断，您可以继续说话");
    } else if (!submit(XIAOTAI_UI_AI_START,0,0,0)) notify("正在连接 AI 对讲");
}
static void end_cb(lv_event_t *e)
{
    /* Use the generation this button displayed, never the latest session. */
    switch (u.app.session) {
    case APP_UI_CALL: case APP_UI_WECHAT:
        if(!submit(XIAOTAI_UI_HANGUP,u.app.live.call.generation,0,0))remember_end(e);
        break;
    case APP_UI_AI: if(!submit(XIAOTAI_UI_AI_STOP,u.app.action_scope.generation,0,0))remember_end(e); break;
    case APP_UI_STREAM: submit(XIAOTAI_UI_VIEW_CLOSE,u.app.action_scope.generation,0,0); break;
    case APP_UI_ROOM: submit(XIAOTAI_UI_ROOM_DISCONNECT,u.app.action_scope.generation,0,0); break;
    default: break;
    }
}
static void home_contacts_cb(lv_event_t *e)
{
    (void)e;
    render(CONTACTS); submit(XIAOTAI_UI_CONTACTS_REFRESH,0,0,0);
}
static void quick_wechat_cb(lv_event_t *e)
{
    (void)e;
    u.shown_contact_epoch=u.app.contact_owner_epoch;
    u.shown_book=u.app.live.contacts_generation;
    if(u.app.contacts_loading){notify("正在同步联系人…");return;}
    if(!u.app.contact_count){
        u.contacts_dirty=false;
        render(WECHAT_GUIDE);
    }else if(u.app.contact_count==1){
        u.selected=u.contacts[0];
        render(CONTACT);
    }else home_contacts_cb(e);
}
static void resume_wechat_guide(void)
{
    if(u.page!=WECHAT_GUIDE)return;
    if(!u.app.bound || !u.app.live.online || u.app.session!=APP_UI_IDLE ||
       u.app.contact_owner_epoch!=u.shown_contact_epoch){render(HOME);return;}
    if(!u.contacts_dirty)return;
    u.contacts_dirty=false;
    /* A contacts update can arrive much later and is not a request to dial. */
    for(int i=0;i<u.app.contact_count && i<APP_UI_CONTACTS_MAX;i++){
        if(u.contacts[i].wechat){
            render(HOME);
            notify("已添加微信联系人，点绿色电话呼叫");
            return;
        }
    }
}

/* Embed the exact shared mini-program asset, with no filesystem dependency. */
#include "wechat_qr.h"
static void render_wechat_guide(void)
{
    static const lv_image_dsc_t qr = {
        .header = {.magic = LV_IMAGE_HEADER_MAGIC, .cf = LV_COLOR_FORMAT_I1,
                   .w = WECHAT_QR_W, .h = WECHAT_QR_H, .stride = WECHAT_QR_W / 8u},
        .data = wechat_qr_start, .data_size = sizeof(wechat_qr_start)
    };
    header("微信授权",true);
    centered(label(u.screen,"请用微信扫码添加联系人",24,100,672,42,&ui_font_28,TEXT));
    lv_obj_t *image=lv_image_create(u.screen);
    lv_image_set_src(image,&qr);
    lv_obj_set_pos(image,160,150);
    centered(label(u.screen,"添加后回到首页，点绿色电话呼叫",24,565,672,40,&ui_font_24,MUTED));
    button(u.screen,"选择联系人",120,620,480,70,BUTTON,home_contacts_cb,0);
}
static bool is_home_page(Page page){return page==HOME || page==CLOCK;}
static void queue_home_swipe(lv_dir_t direction)
{
    if(!is_home_page(u.page))return;
    Page target=u.page;
    if(direction==LV_DIR_LEFT && u.page==HOME)target=CLOCK;
    if(direction==LV_DIR_RIGHT && u.page==CLOCK)target=HOME;
    if(target==u.page)return;
    u.drag_consumed=true;u.swipe_pending=true;u.swipe_target=target;
    lv_indev_t *in=lv_indev_get_act();if(in)lv_indev_wait_release(in);
}
static void home_gesture_cb(lv_event_t *event)
{ (void)event;lv_indev_t *in=lv_indev_get_act();if(in)queue_home_swipe(lv_indev_get_gesture_dir(in)); }
static void process_home_swipe(void)
{
    if(!u.swipe_pending || pointer_busy())return;
    Page target=(Page)u.swipe_target;u.swipe_pending=false;
    if(is_home_page(u.page))render(target);
}
static void home_pager(void)
{
    for(int i=0;i<2;i++){
        bool active=i==(u.page==CLOCK);
        int center=340+i*40;
        lv_obj_t *dot=panel(u.screen,center-(active?14:5),675,active?28:10,10,active?ACCENT:0x345565);
        lv_obj_set_style_radius(dot,5,0);lv_obj_set_style_border_width(dot,0,0);lv_obj_clear_flag(dot,LV_OBJ_FLAG_CLICKABLE);
    }
}
static void home_shortcuts(void)
{
    u.home_monitor=icon_button(u.screen,5,610,428,84,84,SURFACE,navigate_cb,SOUND_MONITOR);
    lv_obj_t *ai=label(u.home_monitor,"AI",16,51,52,28,&ui_font_24,ACCENT);centered(ai);lv_obj_clear_flag(ai,LV_OBJ_FLAG_CLICKABLE);
    u.recognition_icon_key=-1;
    icon_button(u.screen,2,610,528,84,84,0x1DBD68,quick_wechat_cb,0);
    icon_button(u.screen,3,614,628,76,70,SURFACE,navigate_cb,MENU);
    home_pager();
}
static void setup_home_gesture(void)
{ lv_obj_clear_flag(u.screen,LV_OBJ_FLAG_GESTURE_BUBBLE);lv_obj_add_event_cb(u.screen,home_gesture_cb,LV_EVENT_GESTURE,NULL); }
static void home_glow(void)
{
    /* One static native gradient: no shadow blur, canvas or per-frame allocation. */
    lv_obj_t *glow=panel(u.screen,54,164,612,408,0x164659);
    lv_obj_set_style_radius(glow,204,0);lv_obj_set_style_border_width(glow,0,0);
    lv_obj_set_style_bg_opa(glow,LV_OPA_10,0);lv_obj_set_style_bg_grad_color(glow,color(0x08222D),0);
    lv_obj_set_style_bg_grad_dir(glow,LV_GRAD_DIR_VER,0);lv_obj_clear_flag(glow,LV_OBJ_FLAG_CLICKABLE);
}
static void render_home(void)
{
    home_glow();header("小钛",false);setup_home_gesture();
    lv_obj_t *hero=panel(u.screen,76,164,568,292,BG);
    lv_obj_set_style_bg_opa(hero,LV_OPA_TRANSP,0);lv_obj_set_style_border_width(hero,0,0);
    lv_obj_add_flag(hero,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(hero,input_guard,LV_EVENT_ALL,NULL);lv_obj_add_event_cb(hero,ai_cb,LV_EVENT_CLICKED,NULL);
    u.expression=ui_expression_create(hero,10,11,548,270);
    /* Connection hints and real conversation share one subtitle area. The
     * small role identifies the speaker; it is empty for pre-dialog hints. */
    u.hero_status=label(u.screen,"",44,479,548,32,&ui_font_24,ACCENT);centered(u.hero_status);
    u.subtitle_view=panel(u.screen,44,516,548,128,BG);
    lv_obj_set_style_bg_opa(u.subtitle_view,LV_OPA_TRANSP,0);lv_obj_set_style_border_width(u.subtitle_view,0,0);
    lv_obj_add_flag(u.subtitle_view,LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(u.subtitle_view,LV_OBJ_FLAG_GESTURE_BUBBLE|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scroll_dir(u.subtitle_view,LV_DIR_VER);lv_obj_set_scrollbar_mode(u.subtitle_view,LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(u.subtitle_view,3,LV_PART_SCROLLBAR);lv_obj_set_style_bg_color(u.subtitle_view,color(ACCENT),LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(u.subtitle_view,LV_OPA_40,LV_PART_SCROLLBAR);
    u.caption=label(u.subtitle_view,"",0,0,548,LV_SIZE_CONTENT,&ui_font_caption_28,TEXT);centered(u.caption);
    u.home_end=button(u.screen,"结束对话",54,650,236,48,0x493B48,end_cb,0);
    home_shortcuts();
}
static void render_clock(void)
{
    home_glow();header("小钛",false);setup_home_gesture();
    u.clock_date=label(u.screen,"",80,245,560,42,&ui_font_28,MUTED);centered(u.clock_date);
    u.clock_large=label(u.screen,"--:--",40,304,640,150,&ui_font_clock_112,TEXT);centered(u.clock_large);
    home_shortcuts();
}
static void menu_ai_cb(lv_event_t *event){(void)event;render(HOME);ai_cb(NULL);}
static void render_menu(void)
{
    header("功能菜单",true);
    button(u.screen,"AI 聊天",38,108,310,132,BUTTON,menu_ai_cb,0);
    button(u.screen,"通讯录",372,108,310,132,BUTTON,home_contacts_cb,0);
    button(u.screen,"多人对讲",38,262,310,132,BUTTON,navigate_cb,ROOM);
    if(u.app.settings.supported_mask & (1U<<XIAOTAI_UI_SETTING_HOME_EMOTION))button(u.screen,"表情包",372,262,310,132,BUTTON,navigate_cb,EXPRESSIONS);
    button(u.screen,"设备设置",38,416,310,132,BUTTON,navigate_cb,SETTINGS);
    button(u.screen,"运行状态",372,416,310,132,BUTTON,navigate_cb,STATUS);
    button(u.screen,"声音监测",38,570,310,132,BUTTON,navigate_cb,SOUND_MONITOR);
    button(u.screen,"视频监测",372,570,310,132,BUTTON,navigate_cb,VIDEO_MONITOR);
}
static void refresh_expression_selection(void)
{
    if(!u.expression_title || !u.body)return;
    const char *key=ui_expression_key_at(u.preview_index);
    int variant=u.preview_variant;
    if(!strcmp(u.expression_shown_key,key) && u.expression_shown_variant==variant)return;
    copy_text(u.expression_shown_key,sizeof(u.expression_shown_key),key);u.expression_shown_variant=variant;
    unsigned selected=u.preview_index;
    const char *shown_key=key;
    unsigned shape=ui_expression_variant_count(shown_key)>1 && variant?1u:0u;
    char title[128];snprintf(title,sizeof(title),"%s · %c",ui_expression_name_at(selected),'A'+(int)shape);
    text_if_changed(u.expression_title,title);
    for(unsigned i=0;i<ui_expression_count();i++){
        lv_obj_t *item=lv_obj_get_child(u.body,(int32_t)i);bool checked=i==selected;
        if(lv_obj_has_state(item,LV_STATE_CHECKED)!=checked){
            if(checked)lv_obj_add_state(item,LV_STATE_CHECKED);else lv_obj_clear_state(item,LV_STATE_CHECKED);
        }
    }
    ui_expression_set(shown_key,UI_EXPRESSION_IDLE,0,(uint8_t)shape);
}
static void select_expression_cb(lv_event_t *event)
{
    unsigned n=(unsigned)(uintptr_t)lv_event_get_user_data(event);
    if(n>=ui_expression_count())return;
    u.preview_index=n;
    u.preview_variant=0;
    refresh_expression_selection();
}
static void expression_variant_cb(lv_event_t *event)
{
    (void)event;
    if(ui_expression_variant_count(ui_expression_key_at(u.preview_index))<=1)return;
    u.preview_variant=!u.preview_variant;
    refresh_expression_selection();
}
static void apply_expression_cb(lv_event_t *event)
{
    (void)event;
    if(!(u.app.settings.supported_mask & (1U<<XIAOTAI_UI_SETTING_HOME_EMOTION)))return;
    if(!report(panel_expression(ui_expression_key_at(u.preview_index),u.preview_variant)))render(HOME);
}
static void render_expressions(void)
{
    u.preview_index=0;
    for(unsigned i=0;i<ui_expression_count();++i)
        if(!strcmp(ui_expression_key_at(i),u.app.expression_key))u.preview_index=i;
    u.preview_variant=u.app.expression_variant;
    header("表情包",true);
    u.expression=ui_expression_create(u.screen,220,110,280,138);
    u.expression_title=label(u.screen,"",24,244,672,38,&ui_font_24,ACCENT);centered(u.expression_title);
    button(u.screen,"应用到首页",32,290,316,56,BUTTON,apply_expression_cb,0);
    u.expression_variant_button=button(u.screen,"切换形态",372,290,316,56,BUTTON,expression_variant_cb,0);
    u.body=panel(u.screen,24,366,672,324,BG);lv_obj_add_flag(u.body,LV_OBJ_FLAG_SCROLLABLE);lv_obj_set_scroll_dir(u.body,LV_DIR_VER);
    for(unsigned i=0;i<ui_expression_count();i++){
        lv_obj_t *item=button(u.body,ui_expression_name_at(i),(i%3)*224,(i/3)*76,210,64,SURFACE,select_expression_cb,i);
        lv_obj_set_style_bg_color(item,color(0x164F65),LV_STATE_CHECKED);
        lv_obj_set_style_border_color(item,color(ACCENT),LV_STATE_CHECKED);
        lv_obj_set_style_border_width(item,2,LV_STATE_CHECKED);
    }
    refresh_expression_selection();
}
static void ota_cb(lv_event_t *e)
{
    (void)e;
    if(u.page!=STATUS)return;
    if(!companion_ota_submit(u.ota_generation,u.ota_action))notify("请重新检查升级状态");
}
static void render_status(void)
{
    header("运行状态",true);
    lv_obj_t *card=panel(u.screen,24,124,672,432,SURFACE);
    label(card,"设备与服务",24,24,624,44,&ui_font_36,TEXT);
    u.detail=label(card,"",24,98,624,280,&ui_font_24,MUTED);
    xiaotai_ui_ota_snapshot_t ota;
    u.ota_revision=u.ota_generation=0;
    u.ota_action=0;
    if(companion_ota_read(&ota)){
        char text[160];
        companion_ota_text(&ota,text,sizeof text);
        u.ota_revision=ota.revision;
        u.ota_generation=ota.generation;
        u.ota_action=companion_ota_action(&ota);
        lv_obj_set_height(card,230);
        geometry(u.detail,24,78,624,280);
        lv_obj_add_flag(card,LV_OBJ_FLAG_SCROLLABLE);
        label(u.screen,"关于与固件升级",28,362,256,46,&ui_font_28,ACCENT);
        label(u.screen,text,288,362,408,118,&ui_font_24,TEXT);
        if(u.ota_action)button(u.screen,companion_ota_label(u.ota_action),24,484,672,60,ACCEPT,ota_cb,0);
    }
    button(u.screen,"Wi-Fi 网络",24,588,324,70,BUTTON,navigate_cb,WIFI);
    button(u.screen,"设备绑定",372,588,324,70,BUTTON,navigate_cb,BIND);
}
static void contacts_refresh_cb(lv_event_t *e)
{(void)e;submit(XIAOTAI_UI_CONTACTS_REFRESH,0,0,0);}
static void select_contact_cb(lv_event_t *e)
{
    int index=(int)(intptr_t)lv_event_get_user_data(e);
    if(index<0 || index>=u.shown_contact_count || index>=APP_UI_CONTACTS_MAX)return;
    u.selected=u.shown_contacts[index]; render(CONTACT);
}
static uint8_t selected_action(bool video)
{
    if(!u.shown_book || u.shown_book!=u.app.live.contacts_generation ||
       u.app.contacts_loading || u.shown_contact_epoch!=u.app.contact_owner_epoch)return 0;
    const uint8_t action=companion_dial_action(u.app.live.actions,u.selected.wechat,u.selected.presence,
                                               video,u.selected.video_dir);
    /* A video selection must never dispatch audio or target the other directory. */
    if(video && action!=(u.selected.wechat?XIAOTAI_UI_WECHAT_VIDEO_DIAL:XIAOTAI_UI_VIDEO_DIAL))return 0;
    return action;
}
static void dial_cb(lv_event_t *e)
{
    uint8_t action=selected_action((intptr_t)lv_event_get_user_data(e)!=0);
    if(u.page!=CONTACT || !action || (unsigned)u.selected.index>=APP_UI_CONTACTS_MAX)return;
    if(!submit(action,u.shown_book,(uint16_t)u.selected.index,0)) notify("呼叫请求已提交");
}
static void render_contacts(void)
{
    u.shown_contact_epoch=u.app.contact_owner_epoch;
    u.shown_book=u.app.live.contacts_generation;
    memcpy(u.shown_contacts,u.contacts,sizeof(u.shown_contacts));
    u.shown_contact_count=u.app.contact_count;u.contacts_dirty=false;
    header("通讯录",true);
    label(u.screen,u.app.contacts_loading?"正在同步联系人…":"选择联系人发起通话",24,111,470,38,&ui_font_24,MUTED);
    button(u.screen,"刷新",562,105,134,54,BUTTON,contacts_refresh_cb,0);
    u.body=panel(u.screen,24,177,672,480,BG);
    lv_obj_add_flag(u.body,LV_OBJ_FLAG_SCROLLABLE);lv_obj_set_scroll_dir(u.body,LV_DIR_VER);
    int row=0;
    for(int i=0;i<u.app.contact_count && i<APP_UI_CONTACTS_MAX;i++){
        const AppUiContact *c=&u.contacts[i];
        lv_obj_t *b=button(u.body,"",0,row*102,664,90,SURFACE,select_contact_cb,i);
        lv_obj_t *avatar=panel(b,16,17,56,56,c->wechat?0x1DBD68:0x174861);
        lv_obj_clear_flag(avatar,LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *glyph=label(avatar,c->wechat?"微":"友",0,10,56,38,&ui_font_28,TEXT);centered(glyph);
        label(b,c->name[0]?c->name:"未命名联系人",92,12,500,36,&ui_font_24,TEXT);
        const bool online=c->presence==COMP_PRESENCE_ONLINE;
        const char *status=c->wechat?"微信联系人":online?"设备 · 在线":
                           c->presence==COMP_PRESENCE_OFFLINE?"设备 · 离线":"设备 · 状态未知";
        label(b,status,92,50,500,30,&ui_font_24,online?ACCENT:MUTED);
        ++row;
    }
    if(!row){
        centered(label(u.body,u.app.contacts_loading?"正在加载":"暂无联系人",24,115,616,46,&ui_font_36,TEXT));
        centered(label(u.body,"在小钛平台添加联系人\n微信联系人需要先在小程序授权",40,186,584,100,&ui_font_24,MUTED));
    }
}
static void render_contact(void)
{
    header("联系人",true);
    lv_obj_t *card=panel(u.screen,24,125,672,350,SURFACE);
    centered(label(card,u.selected.wechat?"微信联系人":"设备联系人",24,40,624,40,&ui_font_24,ACCENT));
    centered(label(card,u.selected.name[0]?u.selected.name:"未命名联系人",40,120,592,100,&ui_font_36,TEXT));
    const char *status=u.selected.wechat?"通话前请确认对方已授权":
                       u.selected.presence==COMP_PRESENCE_ONLINE?"当前在线":
                       u.selected.presence==COMP_PRESENCE_OFFLINE?"当前离线":"状态未知";
    centered(label(card,status,24,267,624,40,&ui_font_24,MUTED));
    bool audio=selected_action(false),video=selected_action(true);
    if(audio)button(u.screen,"语音通话",24,535,672,76,ACCEPT,dial_cb,0);
    if(video)button(u.screen,companion_mode_label(u.selected.video_dir,true),24,audio?622:535,672,76,BUTTON,dial_cb,1);
    if(!audio && !video)enabled(button(u.screen,"暂不可呼叫",24,535,672,76,SURFACE,NULL,0),false);
}
static const AppUiContact *selected_contact(const AppUiSnapshot *app)
{
    for(int i=0;i<app->contact_count && i<APP_UI_CONTACTS_MAX;++i){
        const AppUiContact *c=&u.contacts[i];
        if(c->wechat==u.selected.wechat && c->token==u.selected.token)return c;
    }
    return NULL;
}
/* Signal comes only from scan results: an absent/invalid RSSI is unknown,
 * never invented from network connectivity. Levels are display thresholds. */
static unsigned wifi_signal_level(int dbm)
{
    if(dbm>=0 || dbm < -127) return 0;
    return dbm>=-60?3u:dbm>=-75?2u:1u;
}
enum { WIFI_ICON_LOCK=4 };
static int wifi_accesspoint_icon_key(const AppWifiAccessPoint *ap)
{
    return (int)wifi_signal_level(ap->signal_dbm) |
           (ap->security==APP_WIFI_OPEN?0:WIFI_ICON_LOCK);
}
static bool wifi_is_current_row(const AppWifiAccessPoint *ap)
{
    return u.net.has_ip && u.net.current_security!=APP_WIFI_UNSUPPORTED &&
        ap->security==u.net.current_security && !strcmp(ap->ssid,u.net.current_ssid);
}
static int current_wifi_icon_key(void)
{
    for(size_t i=0;i<u.net.ap_count && i<APP_WIFI_MAX_APS;++i){
        const AppWifiAccessPoint *ap=&u.net.aps[i];
        if(wifi_is_current_row(ap) && wifi_signal_level(ap->signal_dbm))return wifi_accesspoint_icon_key(ap);
    }
    return -1;
}
/* Draw local vector arcs and lock; a single non-clickable child leaves the
 * entire row available to touch, without relying on external icon assets. */
static void wifi_icon_draw(lv_event_t *event)
{
    intptr_t key=(intptr_t)lv_event_get_user_data(event);
    if(key<0)key=current_wifi_icon_key();
    if(key<0)return;
    lv_obj_t *obj=lv_event_get_target(event);
    lv_layer_t *ctx=lv_event_get_layer(event);
    lv_area_t bounds;lv_obj_get_coords(obj,&bounds);
    lv_point_t center={bounds.x1+75,bounds.y1+47};
    unsigned level=(unsigned)key&3u;
    lv_draw_arc_dsc_t arc;lv_draw_arc_dsc_init(&arc);
    arc.width=4;arc.rounded=1;arc.opa=LV_OPA_COVER;
    const int radii[]={24,17,10};
    for(int i=0;i<3;++i){
        arc.color=color(level>=(unsigned)(3-i)?TEXT:0x687278);
        draw_arc(ctx,&arc,center,(uint16_t)radii[i],225,315);
    }
    lv_draw_rect_dsc_t dot;lv_draw_rect_dsc_init(&dot);
    dot.bg_opa=LV_OPA_COVER;dot.bg_color=color(level?TEXT:0x687278);dot.radius=LV_RADIUS_CIRCLE;
    lv_area_t point={center.x-3,center.y-3,center.x+3,center.y+3};
    lv_draw_rect(ctx,&dot,&point);
    if(key&WIFI_ICON_LOCK){
        arc.color=color(TEXT);arc.width=3;
        lv_point_t shackle={bounds.x1+20,bounds.y1+31};
        draw_arc(ctx,&arc,shackle,8,180,360);
        lv_draw_rect_dsc_t body;lv_draw_rect_dsc_init(&body);
        body.bg_opa=LV_OPA_COVER;body.bg_color=color(TEXT);body.radius=3;
        lv_area_t box={bounds.x1+10,bounds.y1+30,bounds.x1+30,bounds.y1+47};
        lv_draw_rect(ctx,&body,&box);
        body.bg_color=color(SURFACE);body.radius=LV_RADIUS_CIRCLE;
        lv_area_t hole={bounds.x1+19,bounds.y1+35,bounds.x1+21,bounds.y1+41};
        lv_draw_rect(ctx,&body,&hole);
    }
}
static lv_obj_t *wifi_icon(lv_obj_t *parent,int x,int y,intptr_t key)
{
    lv_obj_t *obj=lv_obj_create(parent);
    lv_obj_remove_style_all(obj);geometry(obj,x,y,104,64);
    lv_obj_clear_flag(obj,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(obj,wifi_icon_draw,LV_EVENT_DRAW_MAIN,(void *)key);
    return obj;
}
static void wifi_scan_cb(lv_event_t *e)
{
    (void)e;
    int r=scan_networks();notify(r?"扫描未受理，请稍后重试":"正在扫描附近网络");
}
static bool wifi_forget_could_disconnect(const AppNetworkSnapshot *net, const AppWifiAccessPoint *ap)
{
    return net->current_ssid[0] && !strcmp(net->current_ssid,ap->ssid) &&
        (net->current_security==ap->security || net->current_security==APP_WIFI_UNSUPPORTED);
}
static const char wifi_disconnect_warning[]="将断开此网络并删除连接记录。";
static void wifi_close_forget(void)
{
    release_held_pointer();
    lv_obj_delete(u.wifi_forget_sheet);
    u.wifi_forget_sheet=u.wifi_forget_note=u.wifi_confirm=u.wifi_cancel=NULL;
}
static void wifi_forget_response(int rc)
{
    if(!u.wifi_forget_sheet)return;
    if(rc==0 || rc==-ENOENT){
        wifi_close_forget();
        notify(rc?"此网络已不在已知网络中":"已忘记此网络");
        return;
    }
    enabled(u.wifi_confirm,true);enabled(u.wifi_cancel,true);
    if(rc==-ESTALE)u.wifi_disconnect_warned=true;
    const char *failure=rc==-ESTALE?"当前网络已切换，请重新确认。":
        rc==-EBUSY?"网络正在使用，请稍后重试。":"忘记网络未完成，请重试。";
    char text[160];
    snprintf(text,sizeof(text),"%s%s",failure,u.wifi_disconnect_warned?wifi_disconnect_warning:"");
    text_if_changed(u.wifi_forget_note,text);
}
static void wifi_forget_choice_cb(lv_event_t *event)
{
    if(u.page!=WIFI || !u.wifi_forget_sheet || u.wifi_forget_pending)return;
    if(!(intptr_t)lv_event_get_user_data(event)){wifi_close_forget();return;}
    AppNetworkSnapshot latest;
    if(panel_companion_read(&(AppUiRead){.network=&latest})<0){text_if_changed(u.wifi_forget_note,"无法确认当前网络，请稍后重试");return;}
    if(latest.list_revision!=u.wifi_ap.list_revision){
        /* A refreshed list requires a fresh confirmation for this exact identity. */
        bool active=!strcmp(latest.current_ssid,u.wifi_ap.ssid) && latest.current_security==u.wifi_ap.security;
        bool found=false;
        for(size_t i=0;i<latest.ap_count;i++){
            const AppWifiAccessPoint *ap=&latest.aps[i];
            if(ap->saved && ap->security==u.wifi_ap.security && !strcmp(ap->ssid,u.wifi_ap.ssid)){found=true;break;}
        }
        if(!latest.list_revision || (!active && !found)){
            wifi_close_forget();u.aps_dirty=true;notify("网络列表已更新，请重新选择");return;
        }
        release_held_pointer();u.wifi_ap.list_revision=latest.list_revision;
        u.wifi_disconnect_warned=wifi_forget_could_disconnect(&latest,&u.wifi_ap);
        text_if_changed(u.wifi_forget_note,u.wifi_disconnect_warned?wifi_disconnect_warning:"网络列表已更新，请再次确认。");
        return;
    }
    if(wifi_forget_could_disconnect(&latest,&u.wifi_ap) && !u.wifi_disconnect_warned){
        /* A switch while the dialog was open requires a second, warned tap. */
        release_held_pointer();wifi_forget_response(-ESTALE);return;
    }
    int rc=panel_provision(UI_WIFI_FORGET,u.wifi_ap.ssid,u.wifi_ap.security,u.wifi_disconnect_warned,NULL,u.wifi_ap.list_revision);
    if(rc){wifi_forget_response(rc);return;}
    u.wifi_forget_pending=true;u.wifi_forget_generation=latest.forget_generation;
    enabled(u.wifi_confirm,false);enabled(u.wifi_cancel,false);
    text_if_changed(u.wifi_forget_note,"正在忘记此网络…");
}
static void wifi_open_forget(const AppWifiAccessPoint *target, const AppNetworkSnapshot *net)
{
    if(u.wifi_forget_sheet)return;
    if(u.wifi_forget_pending){notify("正在忘记网络，请稍候");return;}
    release_held_pointer();
    u.wifi_ap=*target;
    u.wifi_disconnect_warned=wifi_forget_could_disconnect(net,target);
    u.wifi_forget_sheet=panel(u.screen,0,0,PAGE_W,PAGE_H,BG);
    lv_obj_set_style_radius(u.wifi_forget_sheet,0,0);
    lv_obj_set_style_bg_opa(u.wifi_forget_sheet,LV_OPA_70,0);
    lv_obj_add_flag(u.wifi_forget_sheet,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *card=panel(u.wifi_forget_sheet,42,216,636,288,SURFACE);
    label(card,"忘记 Wi-Fi 网络？",24,20,584,44,&ui_font_28,TEXT);
    label(card,target->ssid,24,76,584,70,&ui_font_24,ACCENT);
    const char *note=u.wifi_disconnect_warned?wifi_disconnect_warning:"将删除此网络的连接记录。";
    u.wifi_forget_note=label(card,note,24,148,584,64,&ui_font_24,MUTED);
    u.wifi_cancel=button(card,"取消",24,216,280,56,BUTTON,wifi_forget_choice_cb,0);
    u.wifi_confirm=button(card,"忘记此网络",328,216,280,56,DANGER,wifi_forget_choice_cb,1);
}
static void wifi_current_hold_cb(lv_event_t *e)
{
    (void)e;
    if(u.drag_consumed || u.wifi_forget_sheet || !wifi_is_current_row(&u.shown_current_ap))return;
    AppNetworkSnapshot latest;
    if(panel_companion_read(&(AppUiRead){.network=&latest})<0)return;
    if(latest.connecting || !latest.saved || !latest.has_ip ||
       latest.current_security!=u.shown_current_ap.security || strcmp(latest.current_ssid,u.shown_current_ap.ssid))return;
    wifi_open_forget(&u.shown_current_ap,&latest);
}
static void wifi_join_text(char *text,size_t size,const char *ssid,bool restoring)
{
    snprintf(text,size,"%s%s%s",restoring?"正在恢复":"正在连接",ssid[0]?" ":"",ssid[0]?ssid:"网络");
}
static bool wifi_restoring(const AppNetworkSnapshot *net)
{
    return !strcmp(net->status,"Restoring previous network") ||
        !strcmp(net->status,"Retrying previous network recovery") ||
        !strcmp(net->status,"Previous Wi-Fi associated; waiting for a fresh IP lease");
}
static void wifi_join_requested(const char *ssid,AppWifiSecurity security)
{
    char text[96];wifi_join_text(text,sizeof(text),ssid,false);
    copy_text(u.wifi_requested_ssid,sizeof(u.wifi_requested_ssid),ssid);
    u.wifi_requested_security=security;
    notify(text);
}
static void wifi_select_cb(lv_event_t *e)
{
    if(u.wifi_forget_sheet || (lv_event_get_code(e)==LV_EVENT_LONG_PRESSED && u.drag_consumed))return;
    int i=(int)(intptr_t)lv_event_get_user_data(e);
    if(i<0){memset(&u.wifi_ap,0,sizeof(u.wifi_ap));u.wifi_ap.security=APP_WIFI_WPA2_PSK;u.manual_ssid=true;}
    else {if((size_t)i>=u.shown_ap_count)return;u.wifi_ap=u.shown_aps[i];u.manual_ssid=false;}
    if(u.wifi_ap.security==APP_WIFI_UNSUPPORTED){notify("此网络安全类型暂不支持");return;}
    if(lv_event_get_code(e)==LV_EVENT_LONG_PRESSED){
        if(i>=0 && u.wifi_ap.saved)wifi_open_forget(&u.wifi_ap,&u.net);
        return;
    }
    if(i>=0 && lv_event_get_code(e)==LV_EVENT_CLICKED){
        if(wifi_is_current_row(&u.wifi_ap))return;
        if(u.wifi_ap.saved){
            int rc=panel_provision(UI_WIFI_SAVED,u.wifi_ap.ssid,u.wifi_ap.security,0,NULL,u.wifi_ap.list_revision);
            if(rc==-EKEYREJECTED){notify(wifi_wrong_key_text);return;}
            if(rc==-ENOENT || rc==-ESTALE){u.aps_dirty=true;notify("网络列表已更新，请重新选择");}
            else if(!rc)wifi_join_requested(u.wifi_ap.ssid,u.wifi_ap.security);
            else notify(rc==-EBUSY?"网络正忙，请稍后重试":"连接请求未受理，请检查输入后重试");
            return;
        }
    }
    render(WIFI_EDIT);
}
static void render_wifi(void)
{
    memcpy(u.shown_aps,u.net.aps,sizeof(u.shown_aps));
    u.shown_ap_count=u.net.ap_count<APP_WIFI_MAX_APS?u.net.ap_count:APP_WIFI_MAX_APS;u.aps_dirty=false;
    copy_text(u.shown_current_ap.ssid,sizeof(u.shown_current_ap.ssid),u.net.current_ssid);
    u.shown_current_ap.security=u.net.current_security;
    u.shown_current_ap.list_revision=u.net.list_revision;
    header("Wi-Fi 网络",true);
    u.wifi_scan=button(u.screen,"重新扫描",24,112,324,60,BUTTON,wifi_scan_cb,0);
    button(u.screen,"手动添加网络",372,112,324,60,BUTTON,wifi_select_cb,-1);
    lv_obj_t *card=panel(u.screen,24,186,672,96,SURFACE);
    u.wifi_status=label(card,"",18,9,526,35,&ui_font_24,TEXT);
    lv_label_set_long_mode(u.wifi_status,LV_LABEL_LONG_DOT);
    u.wifi_current_icon=wifi_icon(card,552,0,-1);u.wifi_current_icon_key=-2;
    u.message=label(card,"",18,50,636,36,&ui_font_24,MUTED);
    lv_label_set_long_mode(u.message,LV_LABEL_LONG_DOT);
    lv_obj_add_event_cb(card,input_guard,LV_EVENT_ALL,NULL);
    lv_obj_add_event_cb(card,wifi_current_hold_cb,LV_EVENT_LONG_PRESSED,NULL);
    u.body=panel(u.screen,24,296,672,408,BG);
    lv_obj_add_flag(u.body,LV_OBJ_FLAG_SCROLLABLE);lv_obj_set_scroll_dir(u.body,LV_DIR_VER);
    int y=0;
    for(int saved=1;saved>=0;--saved){
        bool heading=false;
        for(size_t i=0;i<u.shown_ap_count;++i){
            const AppWifiAccessPoint *ap=&u.shown_aps[i];
            if(!!ap->saved!=saved)continue;
            if(wifi_is_current_row(ap))continue;
            if(!heading){
                label(u.body,saved?"已知网络":"其他网络",8,y,648,32,&ui_font_24,MUTED);
                y+=38;heading=true;
            }
            lv_obj_t *b=button(u.body,"",0,y,664,66,SURFACE,wifi_select_cb,(intptr_t)i);
            if(ap->saved)
                lv_obj_add_event_cb(b,wifi_select_cb,LV_EVENT_LONG_PRESSED,(void *)(intptr_t)i);
            lv_obj_t *name=label(b,ap->ssid,16,15,510,38,&ui_font_24,TEXT);
            lv_label_set_long_mode(name,LV_LABEL_LONG_DOT);
            wifi_icon(b,544,0,wifi_accesspoint_icon_key(ap));
            y+=76;
        }
    }
    if(!u.net.ap_count){
        u.wifi_empty=label(u.body,"",24,112,624,70,&ui_font_24,MUTED);
        centered(u.wifi_empty);
    }
}
static void password_visible_cb(lv_event_t *e)
{
    (void)e;if(u.password)lv_textarea_set_password_mode(u.password,!lv_textarea_get_password_mode(u.password));
}
static void manual_wifi_security_cb(lv_event_t *e)
{
    bool needs_password=lv_dropdown_get_selected(lv_event_get_target(e))==0;
    if(!needs_password){
        clear_password();
        lv_textarea_set_password_mode(u.password,true);
        lv_keyboard_set_textarea(u.keyboard,u.ssid);
    }
    lv_textarea_set_placeholder_text(u.password,needs_password?"输入 Wi-Fi 密码":"开放网络，无需密码");
    enabled(u.password,needs_password);enabled(u.show_password,needs_password);
}
static void input_focus_cb(lv_event_t *e)
{if(u.keyboard)lv_keyboard_set_textarea(u.keyboard,lv_event_get_target(e));}
static lv_obj_t *input(lv_obj_t *parent,int x,int y,int w,int h,const char *placeholder,bool password,int max)
{
    lv_obj_t *o=lv_textarea_create(parent);geometry(o,x,y,w,h);style_box(o,SURFACE,14);
    lv_obj_set_style_border_width(o,1,0);lv_obj_set_style_border_color(o,color(LINE),0);
    lv_obj_set_style_border_color(o,color(ACCENT),LV_STATE_FOCUSED);
    lv_obj_set_style_text_color(o,color(TEXT),0);lv_obj_set_style_text_font(o,&ui_font_24,0);
    /* Disabled fields still explain automatic room IDs and open Wi-Fi. */
    lv_obj_set_style_color_filter_opa(o,LV_OPA_TRANSP,LV_STATE_DISABLED);
    lv_obj_set_style_opa(o,LV_OPA_COVER,LV_STATE_DISABLED);
    lv_obj_set_style_bg_color(o,color(BG),LV_STATE_DISABLED);
    lv_obj_set_style_text_color(o,color(MUTED),LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_text_opa(o,LV_OPA_COVER,LV_PART_TEXTAREA_PLACEHOLDER);
    lv_obj_set_style_pad_all(o,12,0);lv_textarea_set_one_line(o,true);
    lv_textarea_set_max_length(o,max);lv_textarea_set_password_mode(o,password);
    lv_textarea_set_placeholder_text(o,placeholder);lv_obj_add_event_cb(o,input_focus_cb,LV_EVENT_FOCUSED,NULL);
    return o;
}
static void wifi_connect_cb(lv_event_t *e)
{
    (void)e;
    AppWifiSecurity security=u.wifi_ap.security;
    const char *ssid=u.ssid?lv_textarea_get_text(u.ssid):u.wifi_ap.ssid;
    const char *password=u.password?lv_textarea_get_text(u.password):"";
    if(!ssid[0] || strlen(ssid)>APP_WIFI_SSID_BYTES){notify("网络名称需要 1～32 字节");return;}
    if(u.manual_ssid && u.security)security=lv_dropdown_get_selected(u.security)==1?APP_WIFI_OPEN:APP_WIFI_WPA2_PSK;
    if(panel_network_known(ssid,security)){
        AppWifiAccessPoint known={.security=security,.saved=1};
        copy_text(known.ssid,sizeof(known.ssid),ssid);
        render(WIFI); /* clears the entered secret; the saved credential stays in the service */
        known.list_revision=u.net.list_revision;
        wifi_open_forget(&known,&u.net);
        if(u.wifi_forget_sheet && !u.wifi_disconnect_warned)
            text_if_changed(u.wifi_forget_note,"连接记录已保存，重新配置前请先忘记此网络。");
        return;
    }
    size_t pn=strlen(password);
    if(security!=APP_WIFI_OPEN && (pn<8 || pn>64 || (pn==64 && strspn(password,"0123456789abcdefABCDEF")!=64))){
        notify("密码需要 8～63 字节，或 64 位十六进制");return;
    }
    /* Rendering invalidates the keyboard text, preserve only the SSID. */
    char name[APP_WIFI_SSID_BYTES+1];
    copy_text(name,sizeof(name),ssid);
    int rc=panel_provision(UI_WIFI_CONNECT,name,security,u.manual_ssid,
                        security==APP_WIFI_OPEN?NULL:password,u.wifi_ap.list_revision);
    if(rc==-ESTALE){render(WIFI);notify("网络列表已更新，请重新选择");return;}
    if(rc){notify(rc==-EBUSY?"网络正忙，请稍后重试":"连接请求未受理，请检查输入后重试");return;}
    clear_password();
    render(WIFI);wifi_join_requested(name,security);
}
static void keyboard_cb(lv_event_t *e)
{
    if(lv_event_get_code(e)==LV_EVENT_CANCEL){render(u.page==WIFI_EDIT?WIFI:ROOM);return;}
    if(lv_event_get_code(e)==LV_EVENT_READY && u.page==WIFI_EDIT)wifi_connect_cb(e);
}
/* LVGL's default special page omits four printable WPA password characters.
 * Its keyboard maps are global, so both arrays must have static lifetime. */
static const char *wifi_special_keys[]={
    "1","2","3","4","5","6","7","8","9","0",LV_SYMBOL_BACKSPACE,"\n",
    "abc","+","&","/","*","=","%","!","?","#","<",">","^","~","\n",
    "\\","@","$","(",")","{","}","[","]",";","\"","'","|","`","\n",
    LV_SYMBOL_KEYBOARD,LV_SYMBOL_LEFT," ",LV_SYMBOL_RIGHT,LV_SYMBOL_OK,""
};
#define WIFI_KEY(width) (LV_BTNMATRIX_CTRL_POPOVER | (width))
static const lv_btnmatrix_ctrl_t wifi_special_control[]={
    WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),
    WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),LV_BTNMATRIX_CTRL_CHECKED|2,
    LV_KEYBOARD_CTRL_BUTTON_FLAGS|2,WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),
    WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),
    WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),
    WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),
    WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),WIFI_KEY(1),
    WIFI_KEY(1),WIFI_KEY(1),
    LV_KEYBOARD_CTRL_BUTTON_FLAGS|2,LV_BTNMATRIX_CTRL_CHECKED|2,6,
    LV_BTNMATRIX_CTRL_CHECKED|2,LV_KEYBOARD_CTRL_BUTTON_FLAGS|2
};
#undef WIFI_KEY
static void render_wifi_edit(void)
{
    header(u.manual_ssid?"添加 Wi-Fi":"连接 Wi-Fi",true);
    if(u.manual_ssid){
        u.ssid=input(u.screen,24,109,450,62,"网络名称（SSID）",false,32);
        u.security=lv_dropdown_create(u.screen);geometry(u.security,494,109,202,62);
        lv_dropdown_set_options(u.security,"需要密码\n开放网络");
        lv_obj_set_style_text_font(u.security,&ui_font_24,0);lv_obj_set_style_text_color(u.security,color(TEXT),0);
        lv_obj_set_style_bg_color(u.security,color(SURFACE),0);
        lv_obj_t *list=lv_dropdown_get_list(u.security);
        lv_obj_set_style_text_font(list,&ui_font_24,0);lv_obj_set_style_text_color(list,color(TEXT),0);
        lv_obj_set_style_bg_color(list,color(SURFACE),0);lv_obj_set_style_border_color(list,color(LINE),0);
        lv_obj_set_style_bg_color(list,color(BUTTON),LV_PART_SELECTED);lv_obj_set_style_text_color(list,color(TEXT),LV_PART_SELECTED);
    }else label(u.screen,u.wifi_ap.ssid,24,112,672,64,&ui_font_28,TEXT);
    u.password=input(u.screen,24,192,520,62,"输入 Wi-Fi 密码",true,64);
    u.show_password=button(u.screen,"显 / 隐",564,192,132,62,BUTTON,password_visible_cb,0);
    if(u.wifi_ap.security==APP_WIFI_OPEN && !u.manual_ssid){
        lv_textarea_set_placeholder_text(u.password,"开放网络，无需密码");enabled(u.password,false);enabled(u.show_password,false);
    }
    button(u.screen,"连接网络",24,279,672,68,ACCEPT,wifi_connect_cb,0);
    label(u.screen,"密码仅用于连接此网络，不会显示在日志中",24,357,672,36,&ui_font_24,MUTED);
    if(!u.manual_ssid && u.wifi_ap.security==APP_WIFI_OPEN)return;
    u.keyboard=lv_keyboard_create(u.screen);geometry(u.keyboard,8,406,704,292);
    lv_keyboard_set_map(u.keyboard,LV_KEYBOARD_MODE_SPECIAL,wifi_special_keys,wifi_special_control);
    lv_obj_set_style_bg_color(u.keyboard,color(BG),0);
    lv_obj_set_style_bg_color(u.keyboard,color(SURFACE),LV_PART_ITEMS);
    lv_obj_set_style_text_color(u.keyboard,color(TEXT),LV_PART_ITEMS);
    lv_obj_set_style_text_font(u.keyboard,&ui_font_24,LV_PART_ITEMS);
    lv_obj_set_style_bg_color(u.keyboard,color(0x23566D),LV_PART_ITEMS|LV_STATE_CHECKED);
    lv_obj_set_style_text_color(u.keyboard,color(TEXT),LV_PART_ITEMS|LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(u.keyboard,color(0x1B789D),LV_PART_ITEMS|LV_STATE_PRESSED);
    lv_obj_set_style_border_width(u.keyboard,0,LV_PART_ITEMS);
    lv_obj_add_event_cb(u.keyboard,keyboard_cb,LV_EVENT_READY,NULL);
    lv_obj_add_event_cb(u.keyboard,keyboard_cb,LV_EVENT_CANCEL,NULL);
    lv_keyboard_set_textarea(u.keyboard,u.manual_ssid?u.ssid:u.password);
    if(u.manual_ssid)lv_obj_add_event_cb(u.security,manual_wifi_security_cb,LV_EVENT_VALUE_CHANGED,NULL);
}
static void bind_refresh_cb(lv_event_t *e)
{(void)e;report(panel_reconnect());}
static void bind_decision_cb(lv_event_t *e)
{
    if(!u.app.binding_ticket)return;
    /* The view refresh interval may exceed one whole tap. A fresh snapshot
     * may invalidate a tap, never retarget it to a new grant. */
    AppUiSnapshot latest;
    if (panel_companion_read(&(AppUiRead){.state=&latest})) return;
    if(latest.phase!=APP_UI_BINDING || latest.binding_ticket!=u.app.binding_ticket)return;
    bool accept=(uintptr_t)lv_event_get_user_data(e)!=0;
    submit(accept?XIAOTAI_UI_BIND_CONFIRM:XIAOTAI_UI_BIND_CANCEL,u.app.live.binding.generation,0,0);
}
static void render_binding(void)
{
    header("绑定设备",true);
    centered(label(u.screen,u.app.binding_ticket?"是您在小程序中输入了验证码吗？":
                   "使用自己的小钛账号绑定这台设备",24,126,672,54,&ui_font_28,MUTED));
    lv_obj_t *card=panel(u.screen,24,208,672,240,SURFACE);
    bool deciding=u.app.binding_ticket || u.app.binding_saving || u.app.bound;
    centered(label(card,deciding?"设备绑定":"设备验证码",24,30,624,46,&ui_font_28,ACCENT));
    u.bind_code=label(card,"------",24,108,624,80,&lv_font_montserrat_48,TEXT);centered(u.bind_code);
    u.bind_expiry=label(u.screen,"正在获取验证码",24,467,672,44,&ui_font_24,MUTED);centered(u.bind_expiry);
    if(u.app.binding_ticket){
        centered(label(u.screen,"若非本人操作，请取消",24,523,672,46,&ui_font_28,ACCENT));
        button(u.screen,"取消绑定",24,602,324,70,BUTTON,bind_decision_cb,0);
        button(u.screen,"确认绑定",372,602,324,70,ACCEPT,bind_decision_cb,1);
        return;
    }
    if(u.app.binding_saving || u.app.bound)return;
    centered(label(u.screen,"xiaotai.chat/bind",24,523,672,46,&ui_font_28,ACCENT));
    button(u.screen,"刷新验证码",24,602,324,70,ACCEPT,bind_refresh_cb,0);
    button(u.screen,"Wi-Fi 设置",372,602,324,70,BUTTON,navigate_cb,WIFI);
}
static void decision(lv_event_t *e,bool answer)
{
    unsigned index=(unsigned)(uintptr_t)lv_event_get_user_data(e);
    if(index>=u.ring_count)return;
    const XtActionScope *shown=&u.ring_shown[index];
    int rc=index==0?companion_post_action(answer?XIAOTAI_UI_ANSWER:XIAOTAI_UI_REJECT,
                                         shown->ticket_generation,0,0,NULL)
                   :panel_decide_other_ring(shown,answer);
    if(!rc && !answer)remember_end(e);
    if(rc)notify("设备忙，请稍后重试");
}
static void accept_cb(lv_event_t *e){decision(e,true);}
static void reject_cb(lv_event_t *e){decision(e,false);}
static void video_drawn(lv_event_t *event)
{
    (void)event;
    u.video_redraw_pending=false;
}
static void present_call_video(void)
{
    /* If the LVGL timer already drew the canvas this tick, there is no work.
     * Otherwise present the pending frame without another timer interval. */
    if(u.video_redraw_pending){
        lv_refr_now(NULL);
        u.video_redraw_pending=false;
    }
}
static void release_call_video(void)
{
    /* The worker only copies to this owned buffer; it never holds an LVGL
     * object or this pointer after the snapshot read returns. */
    u.video_redraw_pending=false;
    if(u.video_canvas){lv_obj_delete(u.video_canvas);u.video_canvas=NULL;}
    xt_surface_free(u.video_pixels);u.video_pixels=NULL;u.video_sequence=u.video_poll_at=0;
}
static void refresh_call_video(uint64_t now)
{
    if(u.page!=CALL || !u.video_view)return;
    if(!u.app.connected){
        u.video_redraw_pending=false;
        visible(u.video_canvas,false);visible(u.video_placeholder,true);
        u.video_sequence=0;u.video_poll_at=0;return;
    }
    if(now<u.video_poll_at)return;
    /* Check the latest sequence each owner iteration. The worker separately
     * limits the publication rate; unchanged sequences do not copy
     * pixels or invalidate LVGL. An independent 67 ms check can miss a frame when
     * it runs just before publication. Long stalls skip old check slots. */
    if(!u.video_poll_at || now-u.video_poll_at>=VIDEO_UI_POLL_MS)
        u.video_poll_at=now+VIDEO_UI_POLL_MS;
    else u.video_poll_at+=VIDEO_UI_POLL_MS;
    if(!u.video_pixels){
        u.video_pixels=xt_surface_pixels(1,APP_VIDEO_BYTES);
        if(!u.video_pixels){u.video_poll_at=now+1000;return;}
        u.video_canvas=lv_canvas_create(u.video_view);
        if(!u.video_canvas){xt_surface_free(u.video_pixels);u.video_pixels=NULL;u.video_poll_at=now+1000;return;}
        lv_canvas_set_buffer(u.video_canvas,u.video_pixels,APP_VIDEO_WIDTH,APP_VIDEO_HEIGHT,LV_COLOR_FORMAT_XRGB8888);
        geometry(u.video_canvas,0,0,APP_VIDEO_WIDTH,APP_VIDEO_HEIGHT);
        lv_obj_add_event_cb(u.video_canvas,video_drawn,LV_EVENT_DRAW_MAIN_END,NULL);
        lv_obj_clear_flag(u.video_canvas,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_SCROLLABLE|LV_OBJ_FLAG_GESTURE_BUBBLE);
        visible(u.video_canvas,false);
    }
    AppUiVideo frame = {
        .buffer = {
            .pixels = u.video_pixels, .size_bytes = APP_VIDEO_BYTES,
            .width = APP_VIDEO_WIDTH, .height = APP_VIDEO_HEIGHT,
            .pixel_format = XIAOTAI_UI_SURFACE_PIXEL_XRGB8888,
        },
        .session = u.call_session, .generation = u.call_generation,
        .sequence = u.video_sequence,
    };
    if (panel_companion_read(&(AppUiRead){.video=&frame})) return;
    u.video_sequence = frame.sequence;
    if (!frame.visible && lv_obj_has_flag(u.video_canvas, LV_OBJ_FLAG_HIDDEN)) return;
    /* LVGL expands normal object damage by 5px for transforms. Our canvas
     * has no transform; dirty its exact bounds, including on show/hide. */
    lv_display_t *display=lv_obj_get_disp(u.video_view);
    lv_display_enable_invalidation(display,false);
    visible(u.video_canvas,frame.visible);visible(u.video_placeholder,!frame.visible);
    lv_display_enable_invalidation(display,true);
    lv_area_t area;lv_obj_get_coords(u.video_view,&area);lv_obj_invalidate_area(u.video_view,&area);
    u.video_redraw_pending=frame.visible;
}
static bool call_downlink(void)
{
    return companion_downlink(&u.app.live);
}
static bool call_camera_control(void)
{
    return companion_camera_control(&u.app.live);
}
static int current_call_layout(void)
{
    int mode=((int)u.app.live.call.video_dir<<4) | (u.app.live.call.video?4096:0) | (u.app.live.call_camera_off?8192:0);
    if(!u.app.connected)return mode | (u.app.incoming?1:u.app.answering?3:0);
    return mode | 2 | (call_downlink()?4:0) | (call_camera_control()?8:0);
}
static bool call_layout_changed(void)
{
    if(u.call_layout_state!=current_call_layout() || u.call_generation!=u.app.media_generation ||
       u.call_session!=u.app.session || !same_action_scope(&u.call_scope,&u.app.action_scope) ||
       u.ring_count!=u.app.incoming_count)return true;
    for(unsigned i=0;i<u.ring_count;i++)
        if(u.ring_dir[i]!=u.app.ringing[i].video_dir || !same_action_scope(&u.ring_shown[i],&u.app.ringing[i].scope))return true;
    return false;
}
static lv_obj_t *call_end_button(int y)
{
    lv_obj_t *end=button(u.screen,"结束",600,y,104,64,0x0B2735,end_cb,0);
    lv_obj_set_style_bg_opa(end,LV_OPA_80,0);
    lv_obj_set_style_border_color(end,color(0xCB8994),0);
    lv_obj_set_style_bg_color(end,color(0x633642),LV_STATE_PRESSED);
    return end;
}
static void call_media_cb(lv_event_t *e)
{
    if(u.page!=CALL || !u.app.connected ||
       (u.app.session!=APP_UI_CALL && u.app.session!=APP_UI_WECHAT))return;
    uint8_t action=(uint8_t)(uintptr_t)lv_event_get_user_data(e);
    /* An accepted command is not confirmation that hardware has changed. The
     * next model snapshot owns the icon, label and selected state. */
    if(action!=XIAOTAI_UI_CALL_CAMERA_TOGGLE || call_camera_control())submit(action,u.app.live.call.generation,0,0);
}
static lv_obj_t *call_control(lv_obj_t *bar,const char *title,int kind,int x,lv_event_cb_t cb,intptr_t data)
{
    lv_obj_t *o=button(bar,title,x,(PAGE_H-CALL_CONTROLS_TOP-88)/2,152,88,0x0B2735,cb,data);
    lv_obj_set_style_border_color(o,color(kind==2?0xCB8994:LINE),0);
    lv_obj_set_style_bg_color(o,color(0x462D3B),LV_STATE_CHECKED);
    lv_obj_set_style_border_color(o,color(0xCB8994),LV_STATE_CHECKED);
    lv_obj_set_style_bg_color(o,color(0x155371),LV_STATE_PRESSED);
    lv_obj_t *title_label=lv_obj_get_child(o,0);geometry(title_label,6,49,140,32);
    lv_obj_add_event_cb(o,call_control_draw,LV_EVENT_DRAW_MAIN,(void *)(intptr_t)kind);
    return o;
}
static void refresh_call_control(lv_obj_t *o,bool muted,const char *title)
{
    if(!o)return;
    if(lv_obj_has_state(o,LV_STATE_CHECKED)!=muted){
        if(muted)lv_obj_add_state(o,LV_STATE_CHECKED);else lv_obj_clear_state(o,LV_STATE_CHECKED);
    }
    text_if_changed(lv_obj_get_child(o,0),title);
}
static void render_call(void)
{
    /* Keep incoming/active call controls reachable until the backend ends it. */
    u.call_layout_state=current_call_layout();
    u.call_generation=u.app.media_generation;u.call_session=u.app.session;
    u.call_scope=u.app.action_scope;
    u.ring_count=u.app.incoming_count;
    for(unsigned i=0;i<u.ring_count;i++){
        u.ring_shown[i]=u.app.ringing[i].scope;
        u.ring_dir[i]=u.app.ringing[i].video_dir;
    }
    if(u.ring_count>1){
        header("来电",false);
        for(unsigned i=0;i<u.ring_count;i++){
            const AppRinging *r=&u.app.ringing[i];
            lv_obj_t *card=panel(u.screen,20,101+(int)i*150,680,134,SURFACE);
            lv_obj_t *name=label(card,r->peer[0]?r->peer:"联系人",20,18,332,44,&ui_font_28,TEXT);
            lv_label_set_long_mode(name,LV_LABEL_LONG_DOT);
            const char *kind=companion_mode_label(r->video_dir,r->video);
            label(card,kind,20,58,338,35,&ui_font_24,MUTED);
            if(companion_sends(r->video_dir))label(card,"接听后对方可见画面",20,91,338,35,&ui_font_24,ACCENT);
            button(card,"拒绝",366,27,132,78,DANGER,reject_cb,i);
            button(card,"接听",522,27,132,78,ACCEPT,accept_cb,i);
        }
    }else if(u.app.connected){
        if(call_downlink()){
            u.video_view=panel(u.screen,0,HEADER_HEIGHT,APP_VIDEO_WIDTH,APP_VIDEO_HEIGHT,0x020C11);
            lv_obj_set_style_border_width(u.video_view,0,0);lv_obj_set_style_radius(u.video_view,0,0);
            lv_obj_clear_flag(u.video_view,LV_OBJ_FLAG_CLICKABLE|LV_OBJ_FLAG_GESTURE_BUBBLE);
            u.video_placeholder=label(u.video_view,"暂无视频画面",0,(APP_VIDEO_HEIGHT-56)/2,APP_VIDEO_WIDTH,56,&ui_font_28,MUTED);centered(u.video_placeholder);
        }else{
            u.detail=label(u.screen,u.app.peer[0]?u.app.peer:"联系人",24,208,672,88,&ui_font_36,TEXT);
            centered(u.detail);
            u.message=label(u.screen,"",24,320,672,60,&ui_font_28,MUTED);
            centered(u.message);
        }
        header(companion_call_label(&u.app.live),false);
        lv_obj_t *controls=panel(u.screen,0,CALL_CONTROLS_TOP,PAGE_W,PAGE_H-CALL_CONTROLS_TOP,0x071D28);
        lv_obj_set_style_radius(controls,0,0);lv_obj_set_style_border_width(controls,0,0);
        bool camera=call_camera_control();
        if(camera)u.call_camera=call_control(controls,"摄像头",0,84,call_media_cb,XIAOTAI_UI_CALL_CAMERA_TOGGLE);
        u.call_microphone=call_control(controls,"麦克风",1,camera?284:164,call_media_cb,XIAOTAI_UI_CALL_MIC_TOGGLE);
        u.call_hangup=call_control(controls,"结束",2,camera?484:404,end_cb,0);
    }else{
        header(companion_call_label(&u.app.live),false);
        lv_obj_t *card=panel(u.screen,24,123,672,402,SURFACE);
        centered(label(card,u.app.incoming?(companion_sends(u.app.live.call.video_dir)?"接听后对方可见画面":"来电"):u.app.answering?"正在接听":"正在呼叫",24,37,624,44,&ui_font_28,ACCENT));
        u.detail=label(card,u.app.peer[0]?u.app.peer:"联系人",30,128,612,110,&ui_font_36,TEXT);centered(u.detail);
        u.message=label(card,"",24,280,624,78,&ui_font_28,MUTED);centered(u.message);
        u.call_reject=button(u.screen,"拒绝",24,568,324,96,DANGER,reject_cb,0);
        u.call_accept=button(u.screen,"接听",372,568,324,96,ACCEPT,accept_cb,0);
        u.call_hangup=call_end_button(640);
    }
}
static void bind_room_context(void)
{
    if(!u.app.room.known)return;
    u.room_context_bound=true;
    u.room_action_generation=u.app.room.action_generation;
    copy_text(u.room_action_code,sizeof(u.room_action_code),u.app.room.code);
}
static bool room_context_current(void)
{
    return u.room_context_bound && u.app.room.known &&
        u.room_action_generation==u.app.room.action_generation &&
        !strcmp(u.room_action_code,u.app.room.code);
}
static bool room_action_ready(void)
{
    if(!u.app.room.known){notify("正在同步房间，请稍候");return false;}
    if(!u.app.room.foreground){notify("正在准备房间，请稍候");return false;}
    if(!room_context_current()){notify("房间状态已更新，请返回后重试");return false;}
    if(u.app.room.pending){notify("房间请求处理中，请稍候");return false;}
    return true;
}
static void room_form_cb(lv_event_t *e)
{
    if(u.room_leave_sheet || !room_action_ready())return;
    intptr_t mode=(intptr_t)lv_event_get_user_data(e);
    u.room_create=mode==1 || mode==3;
    u.room_switch=mode==2;
    u.room_password_step=u.room_create;
    if(mode==3){if(!submit_room("",""))notify("正在处理房间请求");return;}
    render(ROOM_FORM);
}
static void room_leave_confirm_cb(lv_event_t *e)
{
    bool leave=(intptr_t)lv_event_get_user_data(e)!=0;
    if(u.room_leave_sheet){lv_obj_delete(u.room_leave_sheet);u.room_leave_sheet=NULL;}
    if(!leave || !room_action_ready())return;
    stop_ptt();
    if (u.app.action_scope.kind==APP_UI_ROOM && u.app.action_scope.generation) {
        if(report(room_target(u.room_action_generation,XIAOTAI_UI_ROOM_LEAVE)))return;
        submit(XIAOTAI_UI_ROOM_LEAVE,u.room_action_generation,0,0);
    }
    else
        report(panel_change_assignment(u.room_action_generation,u.room_action_code,NULL));
}
static void room_leave_cb(lv_event_t *e)
{
    (void)e;if(!room_action_ready() || u.room_leave_sheet)return;
    stop_ptt();
    u.room_leave_sheet=panel(u.screen,48,226,624,270,SURFACE);
    centered(label(u.room_leave_sheet,"退出当前房间？",24,24,576,48,&ui_font_28,TEXT));
    centered(label(u.room_leave_sheet,"返回菜单会暂停收听，保留房间。\n退出后需要重新加入。",24,86,576,78,&ui_font_24,MUTED));
    button(u.room_leave_sheet,"取消",24,186,276,62,BUTTON,room_leave_confirm_cb,0);
    button(u.room_leave_sheet,"确认退出",324,186,276,62,DANGER,room_leave_confirm_cb,1);
    lv_obj_move_foreground(u.room_leave_sheet);
}
static bool room_can_connect(const xiaotai_ui_snapshot_t *s)
{
    return s->online && s->room.state==XIAOTAI_UI_SESSION_IDLE &&
        (s->actions & (UINT64_C(1)<<XIAOTAI_UI_ROOM_JOIN_ASSIGNED)) &&
        s->room.generation==u.room_action_generation && s->room_code[0] &&
        !strcmp(s->room_code,u.room_action_code);
}
static void room_connect_cb(lv_event_t *e)
{
    (void)e;
    if(u.room_leave_sheet || !room_context_current() || !room_can_connect(&u.app.live))return;
    xiaotai_ui_snapshot_t fresh;
    if(report(panel_peek(&fresh)))return;
    if(!room_can_connect(&fresh)){notify("房间状态已更新，请返回后重试");return;}
    submit(XIAOTAI_UI_ROOM_JOIN_ASSIGNED,0,0,0);
}
static void room_refresh_cb(lv_event_t *e)
{(void)e;submit(XIAOTAI_UI_ROOM_SYNC,0,0,0);}
static void room_member_page_cb(lv_event_t *e)
{
    u.room_member_page+=(int)(intptr_t)lv_event_get_user_data(e);refresh_room();
}
/* Key down and key up may see different snapshots. Only the room that
 * accepted this press may receive its release, even after a page change. */
static int room_target(uint64_t generation,uint8_t action)
{
    if(!generation)return -ESTALE;
    xiaotai_ui_snapshot_t fresh;
    int rc=panel_peek(&fresh);
    if(rc)return rc;
    if(fresh.room.generation!=generation)return -ESTALE;
    if(fresh.room.state!=XIAOTAI_UI_SESSION_ACTIVE &&
       !((action==XIAOTAI_UI_ROOM_LEAVE || action==XIAOTAI_UI_ROOM_DISCONNECT) &&
         fresh.room.state==XIAOTAI_UI_SESSION_CONNECTING))return -ESTALE;
    if(!(fresh.actions&(UINT64_C(1)<<action)))return -EPERM;
    if(action==XIAOTAI_UI_ROOM_TALK && !companion_room_can_press(&fresh))return -EPERM;
    return 0;
}

static void release_room_press(void)
{
    if(!u.ptt_generation || u.ptt)return;
    int rc=room_target(u.ptt_generation,XIAOTAI_UI_ROOM_LISTEN);
    if(!rc){
        xiaotai_err_t err=companion_post_action(XIAOTAI_UI_ROOM_LISTEN,u.ptt_generation,0,0,NULL);
        if(err)rc=-EAGAIN; /* Validate the generation again before any retry. */
    }
    if(!rc || rc==-ESTALE)u.ptt_generation=0;
    else u.ptt_retry_at=ui_platform_millis()+60;
}

static void stop_ptt(void)
{
    if(!u.ptt)return;
    u.ptt=false;
    release_room_press();
}
static bool room_can_talk(void)
{
    return u.app.session==APP_UI_ROOM && u.app.connected && u.app.room.connected &&
        u.app.room.foreground && !u.app.room.pending && !u.room_leave_sheet && room_context_current() &&
        u.app.action_scope.generation==u.room_action_generation && u.room_action_generation &&
        companion_ptt_allowed(u.app.live.actions);
}
static void ptt_cb(lv_event_t *e)
{
    lv_event_code_t code=lv_event_get_code(e);
    if(code==LV_EVENT_PRESSED){
        uint64_t shown=u.room_action_generation;
        if(u.ptt_generation || !room_can_talk() || room_target(shown,XIAOTAI_UI_ROOM_TALK)){
            notify("房间状态已更新，请重试");
            return;
        }
        if(!submit(XIAOTAI_UI_ROOM_TALK,shown,0,0)){u.ptt=true;u.ptt_generation=shown;}
    } else if(code==LV_EVENT_RELEASED || code==LV_EVENT_PRESS_LOST || code==LV_EVENT_DELETE)stop_ptt();
}
static const char *room_state_text(void)
{
    const AppUiRoomSnapshot *r=&u.app.room;
    if(!u.app.live.online)return "请联网后重新进入对讲";
    if(!r->known){
        if(r->error_code)return "房间状态未确认";
        return r->phase==APP_UI_ROOM_RECOVERING?"正在同步房间":"请返回后重新进入对讲";
    }
    if(r->pending)return "正在处理房间请求";
    switch(r->phase){
    case APP_UI_ROOM_CONNECTED:return r->connected?"已连接 · 松开收听":"等待连接确认";
    case APP_UI_ROOM_CONNECTING:return r->status[0]?r->status:"正在连接房间";
    case APP_UI_ROOM_PAUSED:return "收听已暂停";
    case APP_UI_ROOM_RECOVERING:return "连接中断，正在恢复";
    case APP_UI_ROOM_ERROR:return "房间暂不可用";
    case APP_UI_ROOM_ASSIGNED:return "点击下方按钮连接房间";
    default:return r->assigned?"等待房间连接":"尚未加入房间";
    }
}
static void refresh_room(void)
{
    if(u.page==ROOM_FORM){
        if(!u.room_context_bound && u.app.room.known)bind_room_context();
        bool current=room_context_current();
        enabled(u.room_form_submit,current && u.app.room.foreground && !u.app.room.pending);
        const char *waiting=u.app.room.error_code?"请返回后重新进入对讲":room_state_text();
        text_if_changed(u.message,!u.app.room.known?waiting:!current?"房间状态已更新，请返回后重试":
            !u.app.room.foreground?"正在准备房间，请稍候":u.app.room.pending?"正在处理房间请求":
            u.app.room.error[0]?u.app.room.error:u.room_password_step && !u.room_create?"无密码直接点击确定":"");
        return;
    }
    if(u.page!=ROOM)return;
    const AppUiRoomSnapshot *r=&u.app.room;
    char text[sizeof(r->status)+sizeof(r->error)];
    const char *state=room_state_text();
    if(r->error[0])snprintf(text,sizeof(text),"%s\n%s",state,r->error);
    else if(r->error_code)snprintf(text,sizeof(text),"%s\n错误码 %d",state,r->error_code);
    else copy_text(text,sizeof(text),state);
    text_if_changed(u.message,text);
    enabled(u.room_leave,r->assigned && r->foreground && !r->pending && room_context_current());
    enabled(u.room_open,r->known && r->foreground && !r->pending && room_context_current());
    enabled(u.room_change,r->known && r->foreground && !r->pending && room_context_current());
    enabled(u.room_refresh,!r->pending && (r->assigned || (r->known && r->foreground && room_context_current())));
    if(u.ptt_button){
        bool connect=r->assigned && u.app.live.room.state==XIAOTAI_UI_SESSION_IDLE;
        visible(u.room_connect,connect);
        enabled(u.room_connect,connect && room_context_current() && room_can_connect(&u.app.live));
        visible(u.ptt_button,!connect);
        enabled(u.ptt_button,room_can_talk());
        text_if_changed(lv_obj_get_child(u.ptt_button,0),u.ptt?"松开结束讲话":"按住讲话");
    }
    int count=r->member_count;
    if(count<0)count=0;
    if(count>APP_UI_ROOM_MEMBERS_MAX)count=APP_UI_ROOM_MEMBERS_MAX;
    int pages=count?(count+2)/3:1;
    if(u.room_member_page<0)u.room_member_page=0;
    if(u.room_member_page>=pages)u.room_member_page=pages-1;
    if(!count)copy_text(text,sizeof(text),r->connected?"等待成员信息":"成员待同步");
    else if(r->members_truncated)snprintf(text,sizeof(text),"成员 %d 位 · 显示前 %d 位",r->total_members>count?r->total_members:count,count);
    else snprintf(text,sizeof(text),"成员 %d 位",r->total_members>count?r->total_members:count);
    text_if_changed(u.room_count,text);
    for(int i=0;i<3;++i){
        int n=u.room_member_page*3+i;visible(u.room_member_row[i],n<count);
        if(n>=count)continue;
        AppUiRoomMember entry;
        if(read_member(u.app.live.revision,(unsigned)n,&entry)){
            visible(u.room_member_row[i],false);
            continue;
        }
        const AppUiRoomMember *member=&entry;
        snprintf(text,sizeof(text),"%s%s",member->name,member->is_self?" · 我":"");
        text_if_changed(u.room_member_name[i],text);
        text_if_changed(u.room_member_state[i],member->speaking?"正在讲话":member->online>0?"在线":member->online==0?"离线":"状态待同步");
        uint32_t fg=member->speaking?ACCENT:MUTED;
        if(u.room_member_state[i] && lv_color_to_u32(lv_obj_get_style_text_color(u.room_member_state[i],0))!=lv_color_to_u32(color(fg)))
            lv_obj_set_style_text_color(u.room_member_state[i],color(fg),0);
    }
    snprintf(text,sizeof(text),"第 %d / %d 页",u.room_member_page+1,pages);text_if_changed(u.room_page_label,text);
    enabled(u.room_previous,u.room_member_page>0);enabled(u.room_next,u.room_member_page+1<pages);
}
static void render_room(void)
{
    u.room_dirty=false;u.room_member_page=0;u.room_context_bound=false;bind_room_context();
    header("多人对讲",true);
    if(!u.app.room.assigned){
        centered(label(u.screen,"和家人朋友一起说话",24,152,672,56,&ui_font_36,TEXT));
        centered(label(u.screen,"创建一个房间，或输入房间号加入\n按住讲话，松开收听",40,244,640,100,&ui_font_24,MUTED));
        u.message=label(u.screen,"",24,354,672,54,&ui_font_24,ACCENT);centered(u.message);
        u.room_open=button(u.screen,"无密码创建",24,428,324,84,ACCEPT,room_form_cb,3);
        u.room_change=button(u.screen,"有密码创建",372,428,324,84,ACCEPT,room_form_cb,1);
        u.room_refresh=button(u.screen,"加入房间",24,539,672,84,BUTTON,room_form_cb,0);
    }else{
        lv_obj_t *card=panel(u.screen,24,110,672,132,SURFACE);
        label(card,"当前房间",24,12,270,34,&ui_font_24,MUTED);
        label(card,u.app.room.code,24,54,270,64,&lv_font_montserrat_48,TEXT);
        u.message=label(card,"",310,20,338,96,&ui_font_24,ACCENT);
        u.room_count=label(u.screen,"成员待同步",28,258,520,36,&ui_font_24,MUTED);
        u.room_refresh=button(u.screen,"刷新",564,252,132,44,BUTTON,room_refresh_cb,0);
        for(int i=0;i<3;++i){
            u.room_member_row[i]=panel(u.screen,24,310+62*i,672,54,SURFACE);
            u.room_member_name[i]=label(u.room_member_row[i],"",18,6,444,42,&ui_font_24,TEXT);
            lv_obj_set_style_text_line_space(u.room_member_name[i],0,0);
            lv_label_set_long_mode(u.room_member_name[i],LV_LABEL_LONG_DOT);
            u.room_member_state[i]=label(u.room_member_row[i],"",464,6,190,42,&ui_font_24,MUTED);
        }
        u.room_previous=button(u.screen,"上一页",24,506,142,44,BUTTON,room_member_page_cb,-1);
        u.room_next=button(u.screen,"下一页",554,506,142,44,BUTTON,room_member_page_cb,1);
        u.room_page_label=label(u.screen,"",186,510,348,36,&ui_font_24,MUTED);centered(u.room_page_label);
        u.room_leave=button(u.screen,"退出房间",24,566,324,56,BUTTON,room_leave_cb,0);
        u.room_change=button(u.screen,"更换房间",372,566,324,56,BUTTON,room_form_cb,2);
        u.room_connect=button(u.screen,"连接房间",24,638,672,64,ACCEPT,room_connect_cb,0);
        u.ptt_button=button(u.screen,"按住讲话",24,638,672,64,ACCEPT,NULL,0);
        lv_obj_add_event_cb(u.ptt_button,ptt_cb,LV_EVENT_ALL,NULL);
    }
    /* Resolve the new row widths before LONG_DOT lays out its first name.
     * Otherwise LVGL can ellipsize against the creation-time zero width. */
    lv_obj_update_layout(u.screen);
}
static void room_submit_cb(lv_event_t *e)
{
    (void)e;if(!room_action_ready())return;
    const char *id=u.ssid?lv_textarea_get_text(u.ssid):"";
    const char *secret=u.password?lv_textarea_get_text(u.password):NULL;
    if(!secret)return;
    if(!u.room_create && !companion_room_length_ok(ROOM_NUMBER,strlen(id))){notify("请输入 6 位房间号");return;}
    if(!u.room_password_step){
        u.room_password_step=true;
        enabled(u.ssid,false);
        visible(u.password,true);
        refresh_room();
        return;
    }
    if(!companion_room_length_ok(u.room_create?ROOM_NEW_SECRET:ROOM_SECRET,strlen(secret))){notify("请输入4位密码");return;}
    if(!submit_room(id,secret)){
        clear_password();render(ROOM);notify("正在处理房间请求");
    }
}
static void room_digit_cb(lv_event_t *e)
{
    int key=(int)(intptr_t)lv_event_get_user_data(e);
    lv_obj_t *field=u.room_password_step?u.password:u.ssid;
    if(!field)return;
    const char digit=companion_room_digit(key);
    if(key==ROOM_KEY_DELETE)lv_textarea_delete_char(field);
    else if(digit)lv_textarea_add_char(field,digit);
}
static void render_room_form(void)
{
    if(!u.room_context_bound)bind_room_context();
    header(u.room_switch?"更换房间":u.room_create?"设置4位密码":"加入房间",true);
    if(!u.room_create){
        u.ssid=input(u.screen,24,119,672,68,"6 位房间号",false,XIAOTAI_UI_ROOM_CODE_DIGITS);
        lv_textarea_set_accepted_chars(u.ssid,"0123456789");
    }
    u.password=input(u.screen,24,212,672,68,u.room_create?"设置4位密码":"4 位密码（可留空）",true,XIAOTAI_UI_ROOM_PASSWORD_DIGITS);
    lv_textarea_set_accepted_chars(u.password,"0123456789");
    visible(u.password,u.room_password_step);
    if(u.room_switch)centered(label(u.screen,"确定后退出当前房间并加入",24,307,672,48,&ui_font_24,TEXT));
    u.message=label(u.screen,"",24,380,672,42,&ui_font_24,MUTED);centered(u.message);
    for(int i=0;i<ROOM_KEY_COUNT;++i){
        const bool submit=i+1==ROOM_KEY_SUBMIT;
        lv_obj_t *key=button(u.screen,companion_room_keys[i],12+(i%3)*234,440+(i/3)*64,226,56,
                             submit?ACCEPT:BUTTON,submit?room_submit_cb:room_digit_cb,i+1);
        if(submit)u.room_form_submit=key;
    }
}
static void slider_cb(lv_event_t *e)
{
    lv_obj_t *slider=lv_event_get_target(e);bool volume=slider==u.volume_slider;
    int value=lv_slider_get_value(slider);char s[48];snprintf(s,sizeof(s),"%s  %d%%",volume?"喇叭音量":"屏幕亮度",value);
    text_if_changed(volume?u.volume_label:u.brightness_label,s);
    if(lv_event_get_code(e)==LV_EVENT_RELEASED)
        submit(volume?XIAOTAI_UI_SET_OUTPUT:XIAOTAI_UI_SETTING_SET,0,(uint16_t)value,
               volume?0:XIAOTAI_UI_SETTING_BRIGHTNESS);
}
static lv_obj_t *slider(int y,int value,int minimum)
{
    lv_obj_t *o=lv_slider_create(u.screen);geometry(o,44,y,632,20);lv_slider_set_range(o,minimum,100);lv_slider_set_value(o,value,LV_ANIM_OFF);
    lv_obj_set_style_bg_color(o,color(BUTTON),LV_PART_MAIN);lv_obj_set_style_bg_color(o,color(ACCENT),LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(o,color(TEXT),LV_PART_KNOB);lv_obj_set_style_pad_all(o,14,LV_PART_KNOB);
    lv_obj_add_event_cb(o,slider_cb,LV_EVENT_VALUE_CHANGED,NULL);lv_obj_add_event_cb(o,slider_cb,LV_EVENT_RELEASED,NULL);return o;
}
static void refresh_wakeword(void)
{
    if(!u.wakeword_note)return;
    int selected=u.wakeword.requested?u.wakeword.sensitivity:APP_WAKEWORD_SENSITIVITY_OFF;
    for(int level=0;level<4;++level){
        lv_obj_t *b=u.wakeword_levels[level];if(!b)continue;
        bool checked=selected==level;
        if(lv_obj_has_state(b,LV_STATE_CHECKED)!=checked){
            if(checked)lv_obj_add_state(b,LV_STATE_CHECKED);
            else lv_obj_clear_state(b,LV_STATE_CHECKED);
        }
    }
    const char *note=u.wakeword.error?"唤醒功能异常，请关闭后重试":!u.wakeword.requested?"关闭后不检测唤醒词":
        !u.app.live.online || !u.app.bound?"联网并绑定后可唤醒":
        u.app.session!=APP_UI_IDLE || u.app.incoming?"对话或通话中，暂停唤醒":
        u.wakeword.state==APP_WAKEWORD_WAITING?"语音唤醒已暂停":
        u.wakeword.state!=APP_WAKEWORD_LISTENING?"语音唤醒准备中，请稍候":
        "说“你好小钛”开始 AI 对讲";
    text_if_changed(u.wakeword_note,note);
}
static void wakeword_level_cb(lv_event_t *event)
{
    if(u.page!=SETTINGS)return;
    int level=(int)(intptr_t)lv_event_get_user_data(event);
    int rc=panel_monitor(UI_MONITOR_WAKEWORD,level);
    panel_companion_read(&(AppUiRead){.wake=&u.wakeword});
    if(rc)notify(level?"唤醒设置未保存，请重试":"唤醒已停止，设置未保存，请重试");
    refresh_wakeword();
}
static void render_settings(void)
{
    header("设备设置",true);
    u.volume_label=label(u.screen,"",24,116,672,44,&ui_font_28,TEXT);
    u.volume_slider=slider(184,u.app.live.volume_percent,0);
    u.brightness_label=label(u.screen,"",24,245,672,44,&ui_font_28,TEXT);
    u.brightness_slider=slider(313,u.app.settings.brightness_percent,5);
    button(u.screen,"Wi-Fi 网络",24,376,324,78,BUTTON,navigate_cb,WIFI);
    button(u.screen,"设备绑定",372,376,324,78,BUTTON,navigate_cb,BIND);
    button(u.screen,"多人对讲",24,477,324,78,BUTTON,navigate_cb,ROOM);
    button(u.screen,"视觉算法",372,477,324,78,BUTTON,navigate_cb,ALGORITHMS);
    if(u.wakeword.error==-ENOTSUP)return;
    lv_obj_t *wake=panel(u.screen,24,578,672,118,SURFACE);
    label(wake,"语音唤醒",18,14,210,40,&ui_font_28,TEXT);
    u.wakeword_note=label(wake,"",18,70,636,32,&ui_font_24,MUTED);
    static const char *names[]={"高","中","低","关闭"};
    static const int levels[]={APP_WAKEWORD_SENSITIVITY_HIGH,APP_WAKEWORD_SENSITIVITY_MEDIUM,
        APP_WAKEWORD_SENSITIVITY_LOW,APP_WAKEWORD_SENSITIVITY_OFF};
    for(int i=0;i<4;++i){
        lv_obj_t *b=button(wake,names[i],242+i*100,14,90,44,BUTTON,wakeword_level_cb,levels[i]);
        u.wakeword_levels[levels[i]]=b;
        lv_obj_set_style_radius(b,12,0);
        lv_obj_set_style_bg_color(b,color(0x1D5765),LV_STATE_CHECKED);
        lv_obj_set_style_border_color(b,color(ACCENT),LV_STATE_CHECKED);
        lv_obj_set_style_border_width(b,2,LV_STATE_CHECKED);
    }
    refresh_wakeword();
}
static const char *recognition_state_text(AppRecognitionState state)
{
    switch(state){
    case APP_RECOGNITION_OFF:return "已关闭";
    case APP_RECOGNITION_WARMUP:return "准备中";
    case APP_RECOGNITION_LISTENING:return "监测进行中";
    case APP_RECOGNITION_CAPTURING:case APP_RECOGNITION_TAIL:return "正在识别声音";
    case APP_RECOGNITION_SUSPENDED:return "已暂停";
    case APP_RECOGNITION_COOLDOWN:return "冷却中";
    case APP_RECOGNITION_BACKPRESSURE:return "等待本次结果";
    default:return "暂不可用";}
}
static int recognition_icon_key(void)
{
    const AppRecognitionSnapshot *r=&u.recognition;
    if(!r->requested_enabled && !r->enabled)return 0;
    if(u.recognition_error || r->state==APP_RECOGNITION_ERROR)return 3;
    if(r->state==APP_RECOGNITION_CAPTURING || r->state==APP_RECOGNITION_TAIL ||
       r->state==APP_RECOGNITION_BACKPRESSURE || r->state==APP_RECOGNITION_WARMUP ||
       r->state==APP_RECOGNITION_SUSPENDED || r->requested_enabled!=r->enabled)return 2;
    return 1;
}
static lv_opa_t ai_vision_text_opa(uint64_t elapsed_ms)
{
    /* 2 second bright/dim/bright cycle, quantized to at most 10 redraws/s.
     * Never disappear completely: the enabled control remains recognizable. */
    unsigned phase=(unsigned)((elapsed_ms/100u)%20u);
    unsigned level=phase<=10u?10u-phase:phase-10u;
    return (lv_opa_t)(LV_OPA_40+(LV_OPA_COVER-LV_OPA_40)*level/10u);
}
static void refresh_ai_vision_at(uint64_t now)
{
    if(!u.header_ai)return;
    bool allowed=u.app.session==APP_UI_AI && u.app.connected;
    visible(u.header_ai,allowed);
    if(allowed)lv_obj_add_flag(u.header_ai,LV_OBJ_FLAG_CLICKABLE);
    else lv_obj_clear_flag(u.header_ai,LV_OBJ_FLAG_CLICKABLE);
    int key=allowed?(u.app.ai_vision_enabled?2:!strcmp(u.app.error,"视频识别暂不可用")?3:1):0;
    if(key!=u.header_ai_key){
        u.header_ai_key=key;
        u.header_ai_started=now;
        lv_obj_set_style_text_color(lv_obj_get_child(u.header_ai,0),color(key==2?ACCENT:key==3?0xF6C36B:MUTED),0);
        lv_obj_invalidate(u.header_ai);
    }
    lv_obj_t *text=lv_obj_get_child(u.header_ai,0);
    lv_opa_t opacity=key==2?ai_vision_text_opa(now-u.header_ai_started):LV_OPA_COVER;
    if(lv_obj_get_style_text_opa(text,LV_PART_MAIN)!=opacity)
        lv_obj_set_style_text_opa(text,opacity,0);
}
static void refresh_ai_vision(void){refresh_ai_vision_at(ui_platform_millis());}
static uint64_t monitor_hash(uint64_t hash,const char *s)
{
    while(s && *s){hash^=(unsigned char)*s++;hash*=UINT64_C(1099511628211);}
    /* Separate adjacent fields, so a moved label/summary boundary is a change. */
    return hash*UINT64_C(1099511628211);
}
static void monitor_append(char *dst,size_t cap,const char *text)
{
    size_t used=strlen(dst);
    if(used<cap)copy_text(dst+used,cap-used,text);
}
static void monitor_capture_result(void)
{
    const AppRecognitionSnapshot *r=&u.recognition;
    if(u.monitor_binding_epoch!=r->binding_epoch || !r->bound){
        u.monitor_binding_epoch=r->binding_epoch;u.monitor_has_result=false;
        u.monitor_replay_revision=0;
        u.monitor_result_hash=u.monitor_ack_hash=u.monitor_updated_ms=0;
        u.monitor_summary[0]=u.monitor_tags[0]=0;
    }
    if(!r->bound || !r->has_current_task){u.monitor_replay_revision=0;return;}
    if(u.monitor_replay_revision!=r->results_revision)u.monitor_replay_revision=0;
    unsigned replay_row=APP_RECOGNITION_MAX_RESULTS;
    const AppRecognitionTask *task=&r->current_task;
    unsigned count=task->result_count<APP_RECOGNITION_MAX_RESULTS?task->result_count:APP_RECOGNITION_MAX_RESULTS;
    AppRecognitionResult result;
    bool any=false,alarm=false,uncertain=false;
    uint64_t hash=monitor_hash(UINT64_C(1469598103934665603),task->request_id);
    for(unsigned i=0;i<count;i++){
        if(panel_recognition_result(r->results_revision,i,&result))return;
        const AppRecognitionResult *item=&result;
        if(!item->has_result && !item->summary[0] && !item->speech_ready)continue;
        if(item->speech_ready && replay_row==APP_RECOGNITION_MAX_RESULTS)replay_row=i;
        any=true;alarm|=item->has_alarm && item->alarm;
        uncertain|=!item->has_alarm || item->uncertainty[0]!=0;
        hash=monitor_hash(hash,item->item_id);hash=monitor_hash(hash,item->summary);
        if(count>1)hash=monitor_hash(hash,item->scheme_name);
        hash=monitor_hash(hash,item->uncertainty);hash^=(unsigned)(item->has_alarm?item->alarm?2:1:0);hash*=UINT64_C(1099511628211);
        if(!item->summary[0]){hash^=(unsigned)(item->speech_ready!=0);hash*=UINT64_C(1099511628211);}
        for(unsigned j=0;j<item->label_count && j<APP_RECOGNITION_MAX_LABELS;j++)hash=monitor_hash(hash,item->labels[j]);
    }
    if(!any || (u.monitor_has_result && hash==u.monitor_result_hash))return;
    /* Build the page off-screen. A refresh between two reads must never
     * publish details from different result sets. */
    struct Preview { char summary[sizeof(u.monitor_summary)], tags[sizeof(u.monitor_tags)]; };
    struct Preview *draft=xt_ui_alloc(sizeof(*draft));
    if(!draft)return;
    draft->summary[0]=draft->tags[0]=0;
    unsigned shown=0;
    for(unsigned i=0;i<count;i++){
        if(panel_recognition_result(r->results_revision,i,&result)){
            xt_ui_free(draft);
            return;
        }
        const AppRecognitionResult *item=&result;
        if(!item->has_result && !item->summary[0] && !item->speech_ready)continue;
        if(shown++)monitor_append(draft->summary,sizeof(draft->summary),"\n\n");
        if(count>1 && item->scheme_name[0]){
            monitor_append(draft->summary,sizeof(draft->summary),item->scheme_name);
            monitor_append(draft->summary,sizeof(draft->summary),"\n");
        }
        monitor_append(draft->summary,sizeof(draft->summary),item->summary[0]?item->summary:
            item->speech_ready?"本次结果可通过语音收听。":"本次暂未提供文字摘要。");
        if(item->uncertainty[0] && item->uncertainty[0]!='{' && item->uncertainty[0]!='['){
            monitor_append(draft->summary,sizeof(draft->summary),"\n");
            monitor_append(draft->summary,sizeof(draft->summary),item->uncertainty);
        }
        for(unsigned j=0;j<item->label_count && j<APP_RECOGNITION_MAX_LABELS;j++){
            if(!item->labels[j][0])continue;
            if(draft->tags[0])monitor_append(draft->tags,sizeof(draft->tags)," · ");
            monitor_append(draft->tags,sizeof(draft->tags),item->labels[j]);
        }
    }
    copy_text(u.monitor_summary,sizeof(u.monitor_summary),draft->summary);
    copy_text(u.monitor_tags,sizeof(u.monitor_tags),draft->tags);
    xt_ui_free(draft);
    u.monitor_has_result=true;u.monitor_alarm=alarm;u.monitor_uncertain=uncertain;
    u.monitor_replay_revision=replay_row<count?r->results_revision:0;
    u.monitor_replay_row=(uint16_t)replay_row;
    u.monitor_result_hash=hash;u.monitor_updated_ms=task->updated_mono_ms?task->updated_mono_ms:ui_platform_millis();
    if(u.recognition_view)lv_obj_scroll_to_y(u.recognition_view,0,LV_ANIM_OFF);
}
static void monitor_set_switch(lv_obj_t *obj,bool checked)
{
    if(!obj || lv_obj_has_state(obj,LV_STATE_CHECKED)==checked)return;
    if(checked)lv_obj_add_state(obj,LV_STATE_CHECKED);else lv_obj_clear_state(obj,LV_STATE_CHECKED);
}
static void monitor_switch_cb(lv_event_t *event)
{
    if(u.page!=SOUND_MONITOR)return;
    bool speech=(intptr_t)lv_event_get_user_data(event)!=0;
    lv_obj_t *obj=lv_event_get_target(event);int value=lv_obj_has_state(obj,LV_STATE_CHECKED);
    int rc=speech?panel_monitor(UI_MONITOR_SPEECH,value):panel_monitor(UI_MONITOR_SOUND,value);
    if(rc<0){
        if(!speech && !value && rc==-EIO)u.recognition.requested_enabled=0;
        notify(speech?"播报设置未保存，请重试":rc==-EIO?
            (value?"监测开启设置未保存，请重试":"监测已停止，关闭设置未保存，请重试"):
            "监测设置失败，请检查设备连接");
    }
    else if(speech)u.recognition.speech_enabled=value;
    else u.recognition.requested_enabled=value;
    refresh_recognition(true);
}
static lv_obj_t *monitor_switch(lv_obj_t *parent,int x,int y,lv_event_cb_t callback,intptr_t data)
{
    lv_obj_t *o=lv_switch_create(parent);lv_obj_remove_style_all(o);geometry(o,x,y,64,34);
    /* Explicit local styles keep consent visible on the first frame without
     * a theme transition, while retaining the native switch input behavior. */
    lv_obj_set_style_bg_opa(o,LV_OPA_COVER,LV_PART_MAIN);
    lv_obj_set_style_radius(o,LV_RADIUS_CIRCLE,LV_PART_MAIN);
    lv_obj_set_style_bg_color(o,color(0x456474),LV_PART_MAIN);
    lv_obj_set_style_bg_opa(o,LV_OPA_COVER,LV_PART_INDICATOR|LV_STATE_CHECKED);
    lv_obj_set_style_radius(o,LV_RADIUS_CIRCLE,LV_PART_INDICATOR);
    lv_obj_set_style_bg_color(o,color(ACCENT),LV_PART_INDICATOR|LV_STATE_CHECKED);
    lv_obj_set_style_bg_opa(o,LV_OPA_COVER,LV_PART_KNOB);
    lv_obj_set_style_radius(o,LV_RADIUS_CIRCLE,LV_PART_KNOB);
    lv_obj_set_style_bg_color(o,color(TEXT),LV_PART_KNOB);
    lv_obj_set_style_pad_all(o,-3,LV_PART_KNOB);
    lv_obj_set_ext_click_area(o,8);
    lv_obj_clear_flag(o,LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(o,callback,LV_EVENT_VALUE_CHANGED,(void *)data);
    return o;
}
static void monitor_ack_cb(lv_event_t *event)
{
    (void)event;if(u.page!=SOUND_MONITOR)return;
    u.monitor_ack_hash=u.monitor_result_hash;
    panel_monitor(UI_MONITOR_STOP_SPEECH,0);
    refresh_recognition(true);
}
static void monitor_replay_cb(lv_event_t *event)
{
    (void)event;if(u.page!=SOUND_MONITOR)return;
    if(u.recognition.speech_playing)panel_monitor(UI_MONITOR_STOP_SPEECH,0);
    else if(!u.monitor_replay_revision || panel_replay_result(u.monitor_replay_revision,u.monitor_replay_row)<0)notify("本次语音暂不可用");
}
static void monitor_close_sheet(bool save)
{
    if(!u.recognition_sheet)return;
    if(save){
        if(panel_monitor(UI_MONITOR_COOLDOWN,u.recognition_cooldown_draft)<0){notify("冷却设置未保存，请重试");return;}
        u.recognition.cooldown_seconds=u.recognition_cooldown_draft;
    }
    lv_obj_delete(u.recognition_sheet);u.recognition_sheet=NULL;
    for(unsigned i=0;i<3;i++)u.recognition_options[i]=NULL;
    refresh_recognition(true);
}
static void monitor_sheet_cb(lv_event_t *event)
{
    if(u.page!=SOUND_MONITOR || !u.recognition_sheet)return;
    unsigned action=(unsigned)(uintptr_t)lv_event_get_user_data(event);
    if(action==0 || action==1){monitor_close_sheet(action==1);return;}
    if(action!=30 && action!=60 && action!=120)return;
    u.recognition_cooldown_draft=action;
    static const unsigned values[]={30,60,120};
    for(unsigned i=0;i<3;i++){
        bool selected=values[i]==action;
        lv_obj_set_style_bg_color(u.recognition_options[i],color(selected?ACCEPT:BUTTON),0);
        lv_obj_set_style_border_color(u.recognition_options[i],color(selected?ACCENT:LINE),0);
    }
}
static void monitor_cooldown_cb(lv_event_t *event)
{
    (void)event;if(u.page!=SOUND_MONITOR || u.recognition_sheet)return;
    panel_monitor(UI_MONITOR_STOP_SPEECH,0);
    u.recognition_cooldown_draft=u.recognition.cooldown_seconds;
    if(u.recognition_cooldown_draft!=30 && u.recognition_cooldown_draft!=120)u.recognition_cooldown_draft=60;
    u.recognition_sheet=panel(u.screen,0,82,PAGE_W,PAGE_H-82,BG);
    lv_obj_set_style_radius(u.recognition_sheet,0,0);lv_obj_set_style_bg_opa(u.recognition_sheet,LV_OPA_80,0);
    lv_obj_add_flag(u.recognition_sheet,LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *sheet=panel(u.recognition_sheet,18,236,684,382,SURFACE);
    label(sheet,"监测冷却",24,20,460,42,&ui_font_28,TEXT);
    button(sheet,"关闭",552,14,108,48,SURFACE,monitor_sheet_cb,0);
    label(sheet,"每次监测后，间隔多久再监测",24,80,636,36,&ui_font_24,MUTED);
    static const unsigned values[]={30,60,120};
    for(unsigned i=0;i<3;i++){
        char title[24];snprintf(title,sizeof(title),"%u 秒",values[i]);
        u.recognition_options[i]=button(sheet,title,24+(int)i*216,132,204,72,
            values[i]==u.recognition_cooldown_draft?ACCEPT:BUTTON,monitor_sheet_cb,(intptr_t)values[i]);
    }
    label(sheet,"冷却期间保留当前结果，结束后继续监测。",24,226,636,34,&ui_font_24,MUTED);
    button(sheet,"完成",24,292,636,64,ACCEPT,monitor_sheet_cb,1);
    lv_obj_move_foreground(u.recognition_sheet);
}
static void render_sound_monitor(void)
{
    header("声音监测",true);
    lv_obj_t *capture=panel(u.screen,24,98,326,92,SURFACE);
    label(capture,"声音监测",14,13,210,32,&ui_font_24,TEXT);
    u.recognition_toggle=monitor_switch(capture,246,14,monitor_switch_cb,0);
    u.recognition_note=label(capture,"",14,55,300,30,&ui_font_24,MUTED);
    lv_obj_t *speech=panel(u.screen,370,98,326,92,SURFACE);
    label(speech,"语音播报",14,13,210,32,&ui_font_24,TEXT);
    u.recognition_speech=monitor_switch(speech,246,14,monitor_switch_cb,1);
    u.recognition_speech_note=label(speech,"",14,55,300,30,&ui_font_24,MUTED);
    u.recognition_state=label(u.screen,"",28,202,664,32,&ui_font_24,MUTED);
    lv_obj_t *card=panel(u.screen,24,244,672,330,SURFACE);
    u.recognition_alert=panel(card,0,0,672,66,BUTTON);
    lv_obj_set_style_radius(u.recognition_alert,0,0);
    u.recognition_alert_title=label(u.recognition_alert,"",18,17,480,40,&ui_font_28,TEXT);
    u.recognition_ack=button(u.recognition_alert,"我知道了",526,10,130,46,0x574128,monitor_ack_cb,0);
    u.recognition_tags=label(card,"",16,80,640,52,&ui_font_24,ACCENT);
    lv_label_set_long_mode(u.recognition_tags,LV_LABEL_LONG_DOT);
    u.recognition_caption=label(card,"",16,140,640,30,&ui_font_24,MUTED);
    u.recognition_view=panel(card,16,176,640,106,SURFACE);
    lv_obj_set_style_radius(u.recognition_view,0,0);lv_obj_set_style_border_width(u.recognition_view,0,0);
    lv_obj_add_flag(u.recognition_view,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(u.recognition_view,LV_OBJ_FLAG_GESTURE_BUBBLE|LV_OBJ_FLAG_SCROLL_ELASTIC|LV_OBJ_FLAG_SCROLL_MOMENTUM);
    lv_obj_set_scroll_dir(u.recognition_view,LV_DIR_VER);lv_obj_set_scrollbar_mode(u.recognition_view,LV_SCROLLBAR_MODE_AUTO);
    u.recognition_text=label(u.recognition_view,"",0,0,630,LV_SIZE_CONTENT,&ui_font_28,TEXT);
    u.recognition_updated=label(card,"",16,296,640,30,&ui_font_24,MUTED);
    u.recognition_cooldown=button(u.screen,"",24,588,672,52,SURFACE,monitor_cooldown_cb,0);
    u.recognition_speech_status=label(u.screen,"",28,661,390,32,&ui_font_24,MUTED);
    u.recognition_replay=button(u.screen,"再听一遍",478,652,218,48,BUTTON,monitor_replay_cb,0);
    u.recognition_shown_revision=UINT64_MAX;u.recognition_shown_second=UINT64_MAX;
    refresh_recognition(true);
}
static const char *monitor_service_reason(const AppRecognitionSnapshot *r)
{
    /* Map known reasons to useful product messages; raw errors may contain
     * URLs, response bodies or credentials and never belong on the LCD. */
    static const struct { const char *reason,*message; } reasons[]={
        {"识别额度不足","识别额度不足，恢复后自动继续"},
        {"网页端识别开关未开启","请在网页端开启声音识别"},
        {"管理员未允许识别","请联系管理员开通声音识别"},
        {"尚未选择识别类型","请在网页端选择识别类型"},
        {"识别类型已停用","识别类型已停用，请检查服务设置"},
        {"识别额度不足或服务限流","识别额度不足或请求过多，稍后重试"},
        {"识别模型服务不可用","识别服务暂不可用，正在重试"},
        {"识别类型或模型服务不可用","识别服务暂不可用，正在重试"},
        {"识别凭证失效，等待刷新","服务认证失效，正在重新连接"},
        {"设备归属无效","设备绑定无效，请重新绑定"},
        {"设备识别归属无效","设备绑定无效，请重新绑定"},
        {"录音超过服务大小限制","录音超出服务限制，请检查服务设置"},
        {"识别格式或配置被拒绝","声音格式或识别设置不受支持"}
    };
    if(r->enabled && r->effective_enabled && r->state!=APP_RECOGNITION_SUSPENDED && r->state!=APP_RECOGNITION_ERROR)return NULL;
    for(size_t i=0;i<sizeof(reasons)/sizeof(reasons[0]);++i)
        if(!strcmp(r->error,reasons[i].reason))return reasons[i].message;
    if(!r->config_valid){
        if(r->last_http_status==401)return "服务认证失效，正在重新连接";
        if(r->last_http_status==403)return "识别服务拒绝访问，请检查设备绑定";
        if(r->last_http_status==429)return "识别请求受限，正在重试";
        if(r->last_http_status==503)return "识别服务暂不可用，正在重试";
    }
    if(r->state==APP_RECOGNITION_SUSPENDED || r->state==APP_RECOGNITION_ERROR){
        static const struct { const char *status,*message; } capture[]={
            {"通话优先，声音识别已暂停","通话中，声音监测已暂停"},
            {"设备正在播放，识别已暂停","设备正在播放，声音监测已暂停"},
            {"正在播报，声音监测已暂停","正在播报，声音监测已暂停"},
            {"麦克风已关闭","麦克风已关闭，声音监测已暂停"},
            {"麦克风或检测故障","声音采集或检测异常，请检查麦克风"},
            {"声音监听初始化失败，5秒后重试","声音采集启动失败，正在重试"},
            {"采样序号无效，录音未提交","声音采集异常，本次录音未提交"},
            {"采样格式或序号无效","声音采集异常，本次录音未提交"},
            {"末段不足1秒，录音未提交","有效录音不足，本次未提交"},
            {"识别配置限制不兼容","声音识别设置不兼容，请检查服务设置"}
        };
        for(size_t i=0;i<sizeof(capture)/sizeof(capture[0]);++i)
            if(!strcmp(r->status,capture[i].status))return capture[i].message;
    }
    return NULL;
}
static void refresh_recognition(bool force)
{
    if(u.page!=SOUND_MONITOR || !u.recognition_text)return;
    const AppRecognitionSnapshot *r=&u.recognition;
    uint64_t now=ui_platform_millis(),second=now/1000;
    if(!force && u.recognition_shown_revision==r->revision && u.recognition_shown_second==second && u.recognition_net==u.net.has_ip)return;
    u.recognition_shown_revision=r->revision;u.recognition_shown_second=second;u.recognition_net=u.net.has_ip;
    monitor_capture_result();
    bool on=r->requested_enabled!=0;
    monitor_set_switch(u.recognition_toggle,on);
    enabled(u.recognition_toggle,on || !r->enabled);
    monitor_set_switch(u.recognition_speech,r->speech_enabled!=0);
    text_if_changed(u.recognition_note,on?(r->state==APP_RECOGNITION_SUSPENDED?"已开启，等待恢复":"已开启，留意声音"):"已关闭，不采集声音");
    text_if_changed(u.recognition_speech_note,!r->speech_enabled?"已关闭，仅显示文字":on?"新结果自动播报":"监测开启后生效");
    char text[192];const char *reason=monitor_service_reason(r);
    if(!on)copy_text(text,sizeof(text),r->enabled?"正在停止监测":"等待你开启监测");
    else if(u.recognition_error)copy_text(text,sizeof(text),"无法读取声音监测状态，请稍后重试");
    else if(!u.net.has_ip)copy_text(text,sizeof(text),"等待网络连接");
    else if(!r->bound)copy_text(text,sizeof(text),"请先完成设备绑定");
    else if(!r->runtime_active)copy_text(text,sizeof(text),"等待服务连接");
    else if(!r->configured)copy_text(text,sizeof(text),"尚未配置声音识别服务");
    else if(reason && !strcmp(r->error,"识别额度不足") && r->remaining>=0)
        snprintf(text,sizeof(text),"识别额度不足，剩余 %lld 次",(long long)r->remaining);
    else if(reason)copy_text(text,sizeof(text),reason);
    else if(!r->config_valid)copy_text(text,sizeof(text),r->error[0]?"读取识别设置失败，正在重试":"正在准备监测");
    else if(!r->effective_enabled)copy_text(text,sizeof(text),"服务暂不可用，恢复后自动继续");
    else if(r->state==APP_RECOGNITION_SUSPENDED)copy_text(text,sizeof(text),"声音监测已暂停，等待恢复");
    else if(r->state==APP_RECOGNITION_ERROR)copy_text(text,sizeof(text),"声音采集异常，本次监测未完成");
    else if(r->state==APP_RECOGNITION_CAPTURING || r->state==APP_RECOGNITION_TAIL)
        snprintf(text,sizeof(text),"正在录音 · %u.%u 秒",(unsigned)(r->event_ms/1000),(unsigned)(r->event_ms/100%10));
    else if(r->active_tasks || r->pending_segments)copy_text(text,sizeof(text),"正在分析声音");
    else if(r->cooldown_remaining_ms)snprintf(text,sizeof(text),"冷却中 · %u 秒后继续",(unsigned)((r->cooldown_remaining_ms+999)/1000));
    else if(r->state==APP_RECOGNITION_WARMUP || r->state==APP_RECOGNITION_LISTENING)
        snprintf(text,sizeof(text),"等待声音 · 已缓存 %u.%u 秒",(unsigned)(r->preroll_ms/1000),(unsigned)(r->preroll_ms/100%10));
    else copy_text(text,sizeof(text),recognition_state_text(r->state));
    text_if_changed(u.recognition_state,text);
    bool alarm=on && u.monitor_has_result && u.monitor_alarm;
    const char *title=!on?"声音监测已关闭":!u.monitor_has_result?"等待监测结果":alarm?"需要关注":u.monitor_uncertain?"声音待确认":"本次无需提醒";
    text_if_changed(u.recognition_alert_title,title);
    uint32_t bg=alarm?0x3A2F20:BUTTON,fg=alarm?0xFFD391:TEXT;
    if(lv_color_to_u32(lv_obj_get_style_bg_color(u.recognition_alert,0))!=lv_color_to_u32(color(bg)))lv_obj_set_style_bg_color(u.recognition_alert,color(bg),0);
    if(lv_color_to_u32(lv_obj_get_style_text_color(u.recognition_alert_title,0))!=lv_color_to_u32(color(fg)))lv_obj_set_style_text_color(u.recognition_alert_title,color(fg),0);
    visible(u.recognition_ack,alarm && u.monitor_ack_hash!=u.monitor_result_hash);
    text_if_changed(u.recognition_tags,u.monitor_has_result?u.monitor_tags:"");
    text_if_changed(u.recognition_caption,u.monitor_has_result?(on?"最新摘要":"上次结果"):"监测结果");
    text_if_changed(u.recognition_text,u.monitor_has_result?u.monitor_summary:
        on?"有新结果时，会在这里显示标签、摘要和提醒。":"开启后，这里会显示声音标签、识别摘要和需要关注的提醒。");
    if(u.monitor_has_result){
        uint64_t age=now>=u.monitor_updated_ms?(now-u.monitor_updated_ms)/1000:0;
        if(age<60)copy_text(text,sizeof(text),on?"刚刚更新":"上次结果");
        else if(age<3600)snprintf(text,sizeof(text),"%llu 分钟前更新",(unsigned long long)(age/60));
        else copy_text(text,sizeof(text),"上次监测结果");
        if(u.monitor_alarm && u.monitor_ack_hash==u.monitor_result_hash)monitor_append(text,sizeof(text)," · 已查看");
    }else copy_text(text,sizeof(text),"尚无监测结果");
    text_if_changed(u.recognition_updated,text);
    unsigned seconds=r->cooldown_seconds;
    if(seconds!=30 && seconds!=120)seconds=60;
    snprintf(text,sizeof(text),"监测冷却     %u 秒     >",seconds);
    text_if_changed(lv_obj_get_child(u.recognition_cooldown,0),text);
    const char *speech=!r->speech_enabled?"播报已关闭":!on?"等待开启监测":r->speech_playing?"正在播报":
        r->speech_error[0]?"本次播报暂不可用":"播报已开启";
    text_if_changed(u.recognition_speech_status,speech);
    text_if_changed(lv_obj_get_child(u.recognition_replay,0),r->speech_playing?"停止播报":"再听一遍");
    enabled(u.recognition_replay,on && r->speech_enabled && (r->speech_playing || (r->speech_available && u.monitor_replay_revision)));
}
static void vision_result(lv_obj_t *result, const VisionMonitorSnapshot *snapshot, bool flame)
{
    bool available = flame ? snapshot->flame_available : snapshot->fall_available;
    bool detected = flame ? snapshot->flame_detected : snapshot->fall_suspected;
    bool confirmed = flame ? snapshot->flame_confirmed : snapshot->fall_confirmed;
    unsigned percent = flame ? snapshot->flame_candidate_percent : snapshot->fall_percent;
    char text[100];
    uint32_t foreground = MUTED;

    if (!snapshot->enabled || snapshot->state == VISION_OFF) {
        copy_text(text, sizeof(text), "未检测");
    } else if (snapshot->state == VISION_STARTING) {
        copy_text(text, sizeof(text), "等待检测");
    } else if (snapshot->state == VISION_ACTIVE && !available) {
        snprintf(text, sizeof(text), "模型不可用（%d）", snapshot->error);
    } else if (snapshot->state == VISION_ACTIVE) {
        const char *summary = "未检测到";
        if (confirmed) summary = flame ? "确认明火" : "确认跌倒";
        else if (detected) summary = flame ? "疑似明火" : "疑似跌倒";
        else if (flame && percent) summary = "待确认";
        snprintf(text, sizeof(text), "%s  ·  %s %u%%", summary, flame ? "候选评分" : "评分", percent);
        foreground = confirmed ? 0xFF9D9D : detected ? 0xF6C36B : TEXT;
    } else {
        copy_text(text, sizeof(text), "暂无结果");
    }
    if (strcmp(lv_label_get_text(result), text)) {
        lv_obj_set_style_text_color(result, color(foreground), 0);
        lv_label_set_text(result, text);
    }
}

static const char *vision_alarm_state_text(VisionAlarmStatus state)
{
    switch (state) {
    case VISION_ALARM_ARMED: return "自动呼叫已开启，离开页面仍监测";
    case VISION_ALARM_PENDING: return "已确认告警，准备呼叫";
    case VISION_ALARM_REQUESTED: return "已提交微信视频呼叫";
    case VISION_ALARM_BUSY: return "设备忙，未发起呼叫";
    case VISION_ALARM_UNAVAILABLE: return "服务暂不可用，未发起呼叫";
    case VISION_ALARM_FAILED: return "微信视频呼叫失败";
    case VISION_ALARM_EXPIRED: return "告警已过期，未发起呼叫";
    case VISION_ALARM_AUTH_LOST: return "联系人授权失效，请重新选择";
    default: return "自动呼叫已关闭";
    }
}

static void refresh_vision_monitor(void)
{
    if (u.page != VIDEO_MONITOR || !u.vision_toggle) return;
    VisionMonitorSnapshot snapshot = {0};
    panel_companion_read(&(AppUiRead){.vision=&snapshot});
    char error_text[100];
    const char *status = "监测已关闭";

    if (snapshot.enabled || snapshot.state == VISION_ERROR) {
        switch (snapshot.state) {
        case VISION_OFF: break;
        case VISION_STARTING: status = "正在启动检测"; break;
        case VISION_ACTIVE: status = "正在本地检测"; break;
        case VISION_PAUSED: status = "摄像头忙，监测已暂停"; break;
        case VISION_ERROR:
            snprintf(error_text, sizeof(error_text), "监测异常，错误码 %d", snapshot.error);
            status = error_text;
            break;
        }
    }
    monitor_set_switch(u.vision_toggle, snapshot.enabled != 0);
    text_if_changed(u.vision_status, status);
    vision_result(u.vision_flame, &snapshot, true);
    vision_result(u.vision_fall, &snapshot, false);

    AppVisionAlarmSnapshot alarm = {0};
    panel_companion_read(&(AppUiRead){.alarm=&alarm});
    char text[160];
    if (alarm.name[0]) snprintf(text, sizeof(text), "联系人  %s", alarm.name);
    else copy_text(text, sizeof(text), "尚未选择联系人");
    text_if_changed(u.vision_alarm_name, text);
    const char *reason = alarm.kind == (VISION_ALARM_FIRE | VISION_ALARM_FALL) ? "明火与跌倒" :
                         alarm.kind == VISION_ALARM_FIRE ? "明火" : alarm.kind == VISION_ALARM_FALL ? "跌倒" : "";
    snprintf(text, sizeof(text), "%s%s%s", reason, reason[0] ? " · " : "", vision_alarm_state_text(alarm.status));
    text_if_changed(u.vision_alarm_state, text);
    enabled(u.vision_alarm_enable, !alarm.armed);
    enabled(u.vision_alarm_disable, alarm.armed);
}

static void vision_switch_cb(lv_event_t *event)
{
    if (u.page != VIDEO_MONITOR) return;
    bool enable = lv_obj_has_state(lv_event_get_target(event), LV_STATE_CHECKED);
    panel_monitor(UI_MONITOR_VISION,enable);
    refresh_vision_monitor();
}

static void vision_alarm_disarm_cb(lv_event_t *event)
{
    (void)event;
    if (u.page != VIDEO_MONITOR) return;
    panel_monitor(UI_MONITOR_ALARM_DISARM,1);
    refresh_vision_monitor();
}

static void render_video_monitor(void)
{
    header("视频监测",true);
    lv_obj_t *controls = panel(u.screen, 24, 98, 672, 104, SURFACE);
    label(controls, "本地视频监测", 24, 12, 480, 36, &ui_font_28, TEXT);
    u.vision_toggle = monitor_switch(controls, 574, 16, vision_switch_cb, 0);
    u.vision_status = label(controls, "", 24, 58, 624, 36, &ui_font_24, ACCENT);

    lv_obj_t *flame = panel(u.screen, 24, 216, 672, 78, SURFACE);
    label(flame, "明火检测", 24, 20, 164, 36, &ui_font_28, TEXT);
    u.vision_flame = label(flame, "", 206, 22, 442, 40, &ui_font_24, MUTED);

    lv_obj_t *fall = panel(u.screen, 24, 308, 672, 78, SURFACE);
    label(fall, "跌倒检测", 24, 20, 164, 36, &ui_font_28, TEXT);
    u.vision_fall = label(fall, "", 206, 22, 442, 40, &ui_font_24, MUTED);

    lv_obj_t *alarm = panel(u.screen, 24, 400, 672, 219, SURFACE);
    label(alarm, "微信告警", 24, 14, 624, 38, &ui_font_28, TEXT);
    u.vision_alarm_name = label(alarm, "", 24, 60, 624, 33, &ui_font_24, TEXT);
    lv_label_set_long_mode(u.vision_alarm_name, LV_LABEL_LONG_DOT);
    u.vision_alarm_state = label(alarm, "", 24, 101, 624, 40, &ui_font_24, MUTED);
    u.vision_alarm_enable = button(alarm, "设置自动呼叫", 24, 150, 304, 54, BUTTON, navigate_cb, VIDEO_ALARM);
    u.vision_alarm_disable = button(alarm, "关闭自动呼叫", 344, 150, 304, 54, DANGER, vision_alarm_disarm_cb, 0);

    button(u.screen, "返回菜单", 24, 640, 672, 62, BUTTON, navigate_cb, MENU);
}

static const AppUiContact *vision_alarm_selected_contact(void)
{
    if (!u.app.bound || !u.app.live.online || u.app.contacts_loading || !u.vision_alarm_selected.token ||
        u.vision_alarm_selection_epoch != u.app.contact_owner_epoch) return NULL;
    for (int i = 0; i < u.app.contact_count && i < APP_UI_CONTACTS_MAX; ++i) {
        const AppUiContact *contact = &u.contacts[i];
        if (contact->wechat && contact->token==u.vision_alarm_selected.token) return contact;
    }
    return NULL;
}

static void refresh_vision_alarm_selection(void)
{
    const AppUiContact *contact = vision_alarm_selected_contact();
    char text[120];
    if (contact) snprintf(text, sizeof(text), "已选  %s", contact->name[0] ? contact->name : "未命名联系人");
    else copy_text(text, sizeof(text), "请选择接收告警的联系人");
    text_if_changed(u.vision_alarm_name, text);
    enabled(u.vision_alarm_enable, contact != NULL);
}

static void vision_alarm_select_cb(lv_event_t *event)
{
    int index = (int)(intptr_t)lv_event_get_user_data(event);
    if (u.page != VIDEO_ALARM || index < 0 || index >= u.shown_contact_count ||
        index >= APP_UI_CONTACTS_MAX || !u.shown_contacts[index].wechat) return;
    u.vision_alarm_selected = u.shown_contacts[index];
    u.vision_alarm_selection_epoch = u.shown_contact_epoch;
    refresh_vision_alarm_selection();
}

static void vision_alarm_arm_cb(lv_event_t *event)
{
    (void)event;
    if (u.page != VIDEO_ALARM) return;
    const AppUiContact *contact = vision_alarm_selected_contact();
    if (!contact || arm_alarm(contact->index, u.vision_alarm_selection_epoch) < 0) {
        notify("自动呼叫未开启，请刷新联系人后重试");
        return;
    }
    render(VIDEO_MONITOR);
}

static void render_vision_alarm(void)
{
    header("设置微信告警", true);
    label(u.screen, "确认明火或跌倒后，自动发起微信视频。\n开启后离开页面仍会监测。", 24, 108, 672, 68, &ui_font_24, MUTED);
    label(u.screen, "已授权联系人", 24, 192, 480, 40, &ui_font_28, TEXT);
    lv_obj_t *refresh_contacts = button(u.screen, "刷新", 562, 183, 134, 54, BUTTON, contacts_refresh_cb, 0);
    enabled(refresh_contacts, u.app.bound && u.app.live.online);
    u.body = panel(u.screen, 24, 250, 672, 299, BG);
    lv_obj_add_flag(u.body, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scroll_dir(u.body, LV_DIR_VER);

    u.shown_contact_epoch = u.app.contact_owner_epoch;
    memcpy(u.shown_contacts, u.contacts, sizeof(u.shown_contacts));
    u.shown_contact_count = u.app.contact_count;
    u.contacts_dirty = false;
    int row = 0;
    if (u.app.bound && u.app.live.online && !u.app.contacts_loading) {
        for (int i = 0; i < u.shown_contact_count && i < APP_UI_CONTACTS_MAX; ++i) {
            const AppUiContact *contact = &u.shown_contacts[i];
            if (!contact->wechat || !contact->token) continue;
            lv_obj_t *target = button(u.body, contact->name[0] ? contact->name : "未命名联系人",
                                      0, row++ * 76, 664, 68, SURFACE, vision_alarm_select_cb, i);
            lv_label_set_long_mode(lv_obj_get_child(target, 0), LV_LABEL_LONG_DOT);
        }
    }
    if (!row) {
        const char *message = !u.app.bound ? "请先绑定设备" : !u.app.live.online ? "设备离线，无法确认联系人" :
                              u.app.contacts_loading ? "正在同步联系人…" : "请先在小钛微信小程序中授权联系人";
        centered(label(u.body, message, 24, 70, 624, 100, &ui_font_24, MUTED));
    }
    u.vision_alarm_name = label(u.screen, "", 28, 564, 664, 40, &ui_font_24, ACCENT);
    lv_label_set_long_mode(u.vision_alarm_name, LV_LABEL_LONG_DOT);
    button(u.screen, "取消", 24, 620, 264, 68, BUTTON, navigate_cb, VIDEO_MONITOR);
    u.vision_alarm_enable = button(u.screen, "开启自动呼叫", 308, 620, 388, 68, ACCEPT, vision_alarm_arm_cb, 0);
    refresh_vision_alarm_selection();
}

static void render_algorithms(void)
{
    header("视觉算法",true);
    lv_obj_t *card=panel(u.screen,24,125,672,440,SURFACE);
    label(card,"NPU 扩展能力",24,28,624,50,&ui_font_36,TEXT);
    label(card,"设备具备 1 TOPS NPU，后续可接入\n目标检测、人脸检测等轻量模型。",24,108,624,100,&ui_font_24,MUTED);
    label(card,"从功能菜单打开视频监测",24,244,624,46,&ui_font_28,ACCENT);
    label(card,"启用后显示明火和跌倒的本地检测结果。",24,314,624,84,&ui_font_24,MUTED);
    button(u.screen,"返回设置",24,598,672,72,BUTTON,navigate_cb,SETTINGS);
}
static void render(Page page)
{
    if(page<0 || page>=PAGE_COUNT)return;
    bool overlay=page==CALL && u.app.incoming;
    Page leaving=u.page==CALL?u.return_page:u.page;
    if(!overlay && (leaving==VIDEO_MONITOR || leaving==VIDEO_ALARM) &&
        page!=VIDEO_MONITOR && page!=VIDEO_ALARM)panel_monitor(UI_MONITOR_VISION_LEAVE,0);
    if(page!=VIDEO_ALARM || u.page!=VIDEO_ALARM) {
        memset(&u.vision_alarm_selected,0,sizeof(u.vision_alarm_selected));
        u.vision_alarm_selection_epoch=0;
    }
    if(page!=WIFI)u.wifi_requested_ssid[0]=0;
    /* An asynchronous incoming page must not inherit a held press from the old page. */
    release_held_pointer();
    stop_ptt();
    clear_password();
    release_call_video();
    ui_expression_destroy();
    u.swipe_pending=false;u.drag_consumed=false;
    lv_obj_t *previous_screen=u.screen;
    u.status=u.clock=u.toast=u.body=u.message=u.detail=NULL;
    u.clock_large=u.clock_date=u.header_wifi=u.expression=u.expression_title=u.expression_variant_button=NULL;
    if(!overlay){
        panel_monitor(UI_MONITOR_RECOGNITION_PAGE,page==SOUND_MONITOR);
        if(page==ROOM || page==ROOM_FORM)panel_room_page(true);
        else if((leaving==ROOM || leaving==ROOM_FORM) && u.room_context_bound &&
                !room_target(u.room_action_generation,XIAOTAI_UI_ROOM_DISCONNECT))
            submit(XIAOTAI_UI_ROOM_DISCONNECT,u.room_action_generation,0,0);
    }
    u.header_ai=u.home_monitor=u.recognition_view=u.recognition_text=NULL;
    u.recognition_toggle=u.recognition_speech=u.recognition_state=u.recognition_tags=NULL;
    u.recognition_alert=u.recognition_alert_title=u.recognition_ack=u.recognition_caption=NULL;
    u.recognition_updated=u.recognition_speech_status=u.recognition_replay=u.recognition_cooldown=NULL;
    u.recognition_sheet=u.recognition_note=u.recognition_speech_note=NULL;
    u.vision_toggle=u.vision_status=u.vision_flame=u.vision_fall=NULL;
    u.vision_alarm_name=u.vision_alarm_state=u.vision_alarm_enable=u.vision_alarm_disable=NULL;
    for(unsigned i=0;i<3;i++)u.recognition_options[i]=NULL;
    u.hero_status=u.caption=u.subtitle_view=u.home_end=NULL;
    u.subtitle_text[0]=u.expression_shown_key[0]=0;
    u.ssid=u.password=u.keyboard=u.show_password=u.security=NULL;
    u.bind_code=u.bind_expiry=u.volume_label=u.brightness_label=NULL;
    u.volume_slider=u.brightness_slider=u.ptt_button=NULL;
    memset(u.room_member_name,0,sizeof(u.room_member_name));
    memset(u.room_member_state,0,sizeof(u.room_member_state));
    memset(u.room_member_row,0,sizeof(u.room_member_row));
    u.room_count=u.room_page_label=u.room_previous=u.room_next=u.room_refresh=u.room_connect=NULL;
    u.room_open=u.room_leave=u.room_change=u.room_leave_sheet=u.room_form_submit=NULL;
    memset(u.wakeword_levels,0,sizeof(u.wakeword_levels));u.wakeword_note=NULL;
    u.call_accept=u.call_reject=u.call_hangup=u.call_camera=u.call_microphone=NULL;
    u.wifi_status=u.wifi_scan=u.wifi_current_icon=u.wifi_empty=NULL;
    u.wifi_forget_sheet=u.wifi_forget_note=u.wifi_confirm=u.wifi_cancel=NULL;
    u.video_view=u.video_placeholder=NULL;
    u.page=page;u.screen=lv_obj_create(NULL);style_box(u.screen,BG,0);
    lv_obj_set_style_bg_grad_color(u.screen,color(0x0C2C3C),0);lv_obj_set_style_bg_grad_dir(u.screen,LV_GRAD_DIR_VER,0);
    geometry(u.screen,0,0,PAGE_W,PAGE_H);lv_obj_clear_flag(u.screen,LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_text_font(u.screen,&ui_font_24,0);
    switch(page){case HOME:render_home();break;case CLOCK:render_clock();break;case MENU:render_menu();break;case EXPRESSIONS:render_expressions();break;case STATUS:render_status();break;case CONTACTS:render_contacts();break;
    case CONTACT:render_contact();break;case WIFI:render_wifi();break;case WIFI_EDIT:render_wifi_edit();break;
    case BIND:render_binding();break;case CALL:render_call();break;case ROOM:render_room();break;
    case ROOM_FORM:render_room_form();break;case SETTINGS:render_settings();break;case ALGORITHMS:render_algorithms();break;
    case SOUND_MONITOR:render_sound_monitor();break;case VIDEO_MONITOR:render_video_monitor();break;
    case VIDEO_ALARM:render_vision_alarm();break;
    case WECHAT_GUIDE:render_wechat_guide();break;
    default:break;}
    lv_screen_load(u.screen);
    if(previous_screen)lv_obj_delete(previous_screen);
    u.toast=label(u.screen,"",24,98,672,84,&ui_font_24,TEXT);
    style_box(u.toast,0x17516A,14);lv_obj_set_style_pad_all(u.toast,14,0);
    lv_obj_add_flag(u.toast,LV_OBJ_FLAG_HIDDEN);lv_obj_move_foreground(u.toast);
    u.last_second=-1;refresh(true);
}
static void refresh(bool force)
{
    if(u.page==CALL && call_layout_changed()){render(CALL);return;}
    uint64_t now=ui_platform_millis();char text[640];
    bool ai=u.app.session==APP_UI_AI;
    bool has_ai_text=ai && (u.app.live.ai_speaker==XIAOTAI_UI_SPEAKER_USER ||
        u.app.live.ai_speaker==XIAOTAI_UI_SPEAKER_ASSISTANT) && u.app.ai_text[0];
    if(!ai || !u.ai_active || u.ai_epoch!=u.app.ai_session_epoch){
        u.ai_was_connected=u.ai_ready_seen=u.ai_had_text=false;u.ai_ready_until=0;
    }
    u.ai_epoch=u.app.ai_session_epoch;
    if(ai){
        if(u.app.connected && !u.ai_was_connected && !u.ai_ready_seen && !u.ai_had_text){
            u.ai_ready_seen=true;u.ai_ready_until=now+3500;
        }
        if(has_ai_text){
            u.ai_had_text=true;u.ai_ready_until=0;
        }
        u.ai_was_connected=u.app.connected!=0;
    }
    u.ai_active=ai;
    time_t utc=time(NULL);struct tm tm;localtime_r(&utc,&tm);
    bool time_valid=utc>=1704067200;
    if(u.clock && (force || tm.tm_sec!=u.last_second)){
        if(!time_valid)copy_text(text,sizeof(text),"--:--");
        else snprintf(text,sizeof(text),"%02d:%02d",tm.tm_hour,tm.tm_min);
        text_if_changed(u.clock,text);if(u.clock_large)text_if_changed(u.clock_large,text);u.last_second=tm.tm_sec;
        if(u.clock_date){
            static const char *week[]={"周日","周一","周二","周三","周四","周五","周六"};
            if(!time_valid)copy_text(text,sizeof(text),"等待网络校准时间");
            else snprintf(text,sizeof(text),"%d月%d日 %s",tm.tm_mon+1,tm.tm_mday,week[tm.tm_wday]);
            text_if_changed(u.clock_date,text);
        }
    }
    int header_key=(u.net.has_ip?256:0)+(current_wifi_icon_key()+1);
    if(u.header_wifi && header_key!=u.header_wifi_key){u.header_wifi_key=header_key;lv_obj_invalidate(u.header_wifi);}
    int recognition_key=recognition_icon_key();
    if(u.home_monitor && recognition_key!=u.recognition_icon_key){u.recognition_icon_key=recognition_key;lv_obj_invalidate(u.home_monitor);}
    refresh_ai_vision();
    if(u.toast && now>=u.notice_until)visible(u.toast,false);
    if(u.status)text_if_changed(u.status,phase_text());
    if(u.hero_status){
        const char *role="",*caption="";
        if(ai){
            if(has_ai_text){
                role=u.app.live.ai_speaker==XIAOTAI_UI_SPEAKER_USER?"你":"小钛";caption=u.app.ai_text;
            }else if(!u.ai_had_text){
                if(!u.app.connected)caption="正在连接 AI…";
                else if(now<u.ai_ready_until)caption="连接成功，可以开始对话";
            }
        }else if(u.app.session==APP_UI_STREAM)caption="摄像头与麦克风正在用于实时查看";
        else if(!u.net.has_ip)caption="等待连接 Wi-Fi";
        else if(!u.app.live.online && (u.app.phase==APP_UI_ERROR || u.app.error[0]))caption="Wi-Fi 已连接，云服务暂不可用";
        else if(!u.app.live.online)caption="等待服务连接";
        else if(u.app.error[0])caption=u.app.error;
        else if(u.app.phase==APP_UI_ERROR)caption="对话暂未连接，请点击重试";
        else if(!u.wakeword.requested || u.wakeword.error)caption="点击表情开始对话";
        else if(u.wakeword.state==APP_WAKEWORD_LISTENING)caption="说“你好小钛”或点击表情开始对话";
        else if(u.wakeword.state==APP_WAKEWORD_WAITING)caption="语音唤醒已暂停，可点击表情对话";
        else caption="语音唤醒准备中，可点击表情对话";
        text_if_changed(u.hero_status,role);
        /* Keep the whole current paragraph readable. Follow new text without
         * animation; stable snapshots leave both layout and the reader's
         * scroll position alone without redundant redraws. */
        if(strcmp(u.subtitle_text,caption)){
            copy_text(u.subtitle_text,sizeof(u.subtitle_text),caption);
            char printable[sizeof(u.subtitle_text)*4];
            ui_caption_format(printable,sizeof(printable),u.subtitle_text);
            lv_label_set_text(u.caption,printable);
            lv_obj_update_layout(u.subtitle_view);
            lv_coord_t tail=lv_obj_get_scroll_y(u.subtitle_view)+lv_obj_get_scroll_bottom(u.subtitle_view);
            lv_obj_scroll_to_y(u.subtitle_view,tail>0?tail:0,LV_ANIM_OFF);
        }
        if(u.app.session==APP_UI_AI || u.app.session==APP_UI_STREAM){
            visible(u.home_end,true);
            text_if_changed(lv_obj_get_child(u.home_end,0),u.app.session==APP_UI_STREAM?"结束查看":"结束对话");
        }else visible(u.home_end,false);
    }
    if(u.expression && u.page==HOME){
        UiExpressionPhase phase=u.app.phase==APP_UI_ERROR?UI_EXPRESSION_ERROR:
            u.app.session==APP_UI_AI?(u.app.connected?UI_EXPRESSION_LISTENING:UI_EXPRESSION_THINKING):UI_EXPRESSION_IDLE;
        ui_expression_set(u.app.expression_key,phase,0,(uint8_t)u.app.expression_variant);
    }
    if(u.page==EXPRESSIONS && u.expression_variant_button){
        refresh_expression_selection();
        bool variants=ui_expression_variant_count(ui_expression_key_at(u.preview_index))>1;
        enabled(u.expression_variant_button,variants);
        text_if_changed(lv_obj_get_child(u.expression_variant_button,0),variants?"切换形态 A/B":"仅有形态 A");
    }
    if(u.page==STATUS && u.detail){
        snprintf(text,sizeof(text),"Wi-Fi    %s\n网络地址    %s\n小钛服务    %s\n设备绑定    %s\n当前会话    %s\n视频监测    需手动开启\n声音监测    %s",u.net.has_ip?(u.net.current_ssid[0]?u.net.current_ssid:"已连接"):"未连接",u.net.has_ip?u.net.ipv4:"--",u.app.live.online?"在线":"未连接",u.app.bound?(u.app.live.online?"已绑定":"本地身份已保存，待云端确认"):"待绑定",u.app.session==APP_UI_AI?"AI 聊天":u.app.session==APP_UI_WECHAT?"微信通话":u.app.session==APP_UI_CALL?"设备通话":u.app.session==APP_UI_ROOM?"多人对讲":u.app.session==APP_UI_STREAM?"实时查看":"空闲",u.recognition_error?"状态不可用":recognition_state_text(u.recognition.state));
        text_if_changed(u.detail,text);
    }
    if(u.page==WIFI){
        /* A saved network may be reconnecting; allow the owner to scan for
         * another one, while a manual connection remains protected. */
        enabled(u.wifi_scan,!u.net.scanning && (!u.net.connecting || u.net.automatic_connecting));
        text_if_changed(u.wifi_empty,u.net.scanning?"正在查找附近网络…":"暂无网络，点击重新扫描");
        int icon_key=current_wifi_icon_key();
        if(u.wifi_current_icon && icon_key!=u.wifi_current_icon_key){
            u.wifi_current_icon_key=icon_key;
            visible(u.wifi_current_icon,icon_key>=0);
            lv_obj_invalidate(u.wifi_current_icon);
        }
        const char *ssid=u.net.current_ssid[0]?u.net.current_ssid:"未连接网络";
        if(u.net.connecting)wifi_join_text(text,sizeof(text),u.net.connecting_ssid,wifi_restoring(&u.net));
        else snprintf(text,sizeof(text),"%s%s",u.net.has_ip?"已连接 · ":"",ssid);
        text_if_changed(u.wifi_status,text);
        /* Rollback diagnostics describe the attempted join, not the verified link. */
        bool show_error=u.net.error[0] &&
            !(u.net.has_ip && !u.net.connecting && strstr(u.net.error,"; restoring previous network"));
        if(show_error && !strcmp(u.net.error,wifi_wrong_key_error) && now<u.notice_until &&
           !lv_obj_has_flag(u.toast,LV_OBJ_FLAG_HIDDEN) && !strcmp(u.notice,wifi_wrong_key_text))show_error=false;
        if(u.net.connecting && !show_error){
            /* The previous address may still exist while the new AP is selected. */
            bool waiting_ip=!strcmp(u.net.status,"Waiting for an IP address") ||
                !strcmp(u.net.status,"Connected to Wi-Fi; waiting for an IP address") ||
                !strcmp(u.net.status,"Previous Wi-Fi associated; waiting for a fresh IP lease");
            copy_text(text,sizeof(text),waiting_ip?network_message(false):"");
        }else if(u.net.has_ip && !show_error)snprintf(text,sizeof(text),"IP %s",u.net.ipv4);
        else copy_text(text,sizeof(text),network_message(show_error));
        text_if_changed(u.message,text);
    }
    if(u.page==BIND){
        bool state_text=u.app.bound || u.app.binding_ticket || u.app.binding_saving;
        const lv_font_t *font=state_text?&ui_font_36:&lv_font_montserrat_48;
        if(lv_obj_get_style_text_font(u.bind_code,LV_PART_MAIN)!=font)
            lv_obj_set_style_text_font(u.bind_code,font,0);
        text_if_changed(u.bind_code,u.app.bound?(u.app.live.online?"已绑定":"待云端确认"):
                        u.app.binding_saving?"正在保存":u.app.binding_ticket?"请确认绑定":
                        u.app.live.binding.code[0]?u.app.live.binding.code:"------");
        if(u.app.bound)copy_text(text,sizeof(text),u.app.live.online?"设备已绑定到您的账号":"本地身份已保存，联网后确认绑定");
        else if(u.app.binding_expires>0){int64_t left=u.app.binding_expires-(int64_t)utc;
            if(left>0)snprintf(text,sizeof(text),"验证码剩余 %lld 分 %02lld 秒",(long long)(left/60),(long long)(left%60));
            else copy_text(text,sizeof(text),"验证码已过期，请刷新");}
        else copy_text(text,sizeof(text),u.app.error[0]?u.app.error:
                       u.app.binding_saving?"正在保存绑定信息":
                       u.app.binding_ticket?"请确认后再保存设备身份":
                       u.app.live.binding.code[0]?u.app.status:"正在获取验证码");
        text_if_changed(u.bind_expiry,text);
    }
    if(u.page==CALL){
        text_if_changed(u.detail,u.app.peer[0]?u.app.peer:"联系人");
        const char *s=u.app.incoming&&!u.app.connected?"等待接听":u.app.connected?"通话已连接":"正在建立通话…";
        if(u.app.error[0])s=u.app.error;
        text_if_changed(u.message,s);
        bool ring=u.app.incoming&&!u.app.connected;
        visible(u.call_accept,ring);visible(u.call_reject,ring);visible(u.call_hangup,!ring);
        refresh_call_control(u.call_camera,u.app.camera_muted!=0,u.app.camera_muted?"摄像头已关":"摄像头已开");
        refresh_call_control(u.call_microphone,u.app.microphone_muted!=0,u.app.microphone_muted?"麦克风已关":"麦克风已开");
    }
    refresh_recognition(force);
    refresh_vision_monitor();
    refresh_room();
    if(u.page==SETTINGS && !pointer_busy()){
        refresh_wakeword();
        snprintf(text,sizeof(text),"喇叭音量  %d%%",u.app.live.volume_percent);text_if_changed(u.volume_label,text);
        snprintf(text,sizeof(text),"屏幕亮度  %d%%",u.app.settings.brightness_percent);text_if_changed(u.brightness_label,text);
        lv_slider_set_value(u.volume_slider,u.app.live.volume_percent,LV_ANIM_OFF);lv_slider_set_value(u.brightness_slider,u.app.settings.brightness_percent,LV_ANIM_OFF);
    }
}
/* Reload only after a book change. Never combine rows from two revisions.
 * If the owner is publishing, retry next tick without replacing the display. */
static bool load_directory(const AppUiSnapshot *snapshot)
{
    if ((unsigned)snapshot->contact_count>APP_UI_CONTACTS_MAX) return false;
    AppUiContact next[APP_UI_CONTACTS_MAX]={0};
    for(int i=0;i<snapshot->contact_count;++i)
        if(read_contact(snapshot,(unsigned)i,&next[i]))return false;
    memcpy(u.contacts,next,sizeof(u.contacts));
    return true;
}

static void update_snapshot(void)
{
    AppUiSnapshot app;
    AppNetworkSnapshot net;
    if (panel_companion_read(&(AppUiRead){.state=&app})) return;
    int old_recognition_error=u.recognition_error;
    u.recognition_error=panel_companion_read(
        &(AppUiRead){.wake=&u.wakeword,.recognition=&u.recognition})<0;
    if(u.recognition_error)memset(&u.recognition,0,sizeof(u.recognition));
    if(u.recognition_error!=old_recognition_error)u.recognition_shown_revision=UINT64_MAX;
    if(panel_companion_read(&(AppUiRead){.network=&net})<0)memset(&net,0,sizeof(net));
    bool contacts_changed=app.contact_count!=u.app.contact_count || app.contacts_loading!=u.app.contacts_loading ||
        app.live.contacts_generation!=u.app.live.contacts_generation ||
        app.live.wechat_contacts_revision!=u.app.live.wechat_contacts_revision;
    bool owner_changed=app.contact_owner_epoch!=u.app.contact_owner_epoch || (u.app.bound&&!app.bound);
    if((contacts_changed || owner_changed) && !load_directory(&app)){
        if(owner_changed)memset(u.contacts,0,sizeof(u.contacts));
        /* Keep urgent incoming and hangup controls live even during publication.
         * A missing book is retried without showing any previous owner's rows. */
        app.contact_count=0;
        app.contacts_loading=1;
    }
    bool permissions_changed=app.live.actions!=u.app.live.actions || app.contacts_loading!=u.app.contacts_loading;
    bool recheck_contact=contacts_changed || (app.live.online&&!u.app.live.online);
    bool aps_changed=net.list_revision!=u.net.list_revision || net.ap_count!=u.net.ap_count || memcmp(net.aps,u.net.aps,sizeof(net.aps)) ||
        net.has_ip!=u.net.has_ip || net.current_security!=u.net.current_security ||
        strcmp(net.current_ssid,u.net.current_ssid);
    bool room_changed=app.room.assigned!=u.app.room.assigned || strcmp(app.room.code,u.app.room.code)!=0;
    bool room_ticket_changed=app.room.known!=u.app.room.known ||
        app.room.action_generation!=u.app.room.action_generation || room_changed;
    bool started_ai=app.session==APP_UI_AI && u.app.session!=APP_UI_AI;
    bool was_ringing=u.app.incoming;
    bool had_call=u.app.session==APP_UI_CALL || u.app.session==APP_UI_WECHAT;
    bool has_call=app.session==APP_UI_CALL || app.session==APP_UI_WECHAT;
    bool grant_changed=app.binding_ticket!=u.app.binding_ticket ||
        app.binding_saving!=u.app.binding_saving || app.bound!=u.app.bound;
    bool bind_enter=app.phase==APP_UI_BINDING && (u.app.phase!=APP_UI_BINDING || grant_changed);
    if(grant_changed && u.page==BIND)release_held_pointer();
    bool binding_completed=(u.app.phase==APP_UI_BINDING || !u.app.bound || !u.app.live.online) && app.bound && app.live.online;
    bool scope_changed=!same_action_scope(&u.app.action_scope,&app.action_scope);
    if(scope_changed || ((u.page==ROOM || u.page==ROOM_FORM) && room_ticket_changed))release_held_pointer();
    if(u.ptt && (scope_changed || app.session!=APP_UI_ROOM || !app.connected || !app.room.connected ||
        !app.room.foreground || app.room.pending || room_ticket_changed ||
        !(app.live.actions&(UINT64_C(1)<<XIAOTAI_UI_ROOM_TALK))))stop_ptt();
    if(owner_changed){
        memset(&u.selected,0,sizeof(u.selected));
        memset(&u.vision_alarm_selected,0,sizeof(u.vision_alarm_selected));
        u.vision_alarm_selection_epoch=0;
        memset(u.shown_contacts,0,sizeof(u.shown_contacts));u.shown_contact_count=0;
        u.shown_contact_epoch=0;
    }
    u.contacts_dirty|=contacts_changed || owner_changed;u.aps_dirty|=aps_changed;u.room_dirty|=room_ticket_changed;
    if(u.page==VIDEO_ALARM && app.live.online!=u.app.live.online)u.contacts_dirty=true;
    bool wrong_key=net.manual_wrong_key_generation>u.net.manual_wrong_key_generation;
    bool replaced=has_call && scope_changed && app.live.call.generation!=u.app.live.call.generation;
    if(u.waiting_for_exit && (app.session!=u.app.session || replaced)){
        u.waiting_for_exit=false;
        u.guard_until=has_call?0:ui_platform_millis()+END_GUARD_MS;
    }
    u.app=app;u.net=net;
    if(u.wifi_requested_ssid[0]){
        bool joined=net.has_ip && !net.connecting && net.current_security==u.wifi_requested_security &&
            !strcmp(net.current_ssid,u.wifi_requested_ssid);
        bool reported=net.connecting && (!strcmp(net.connecting_ssid,u.wifi_requested_ssid) ||
            (!net.automatic_connecting && wifi_restoring(&net)));
        if((reported || joined) && !strncmp(u.notice,"正在连接 ",sizeof("正在连接 ")-1)){
            u.notice_until=0;visible(u.toast,false);
        }
        if(wrong_key && !u.wifi_forget_sheet)notify(wifi_wrong_key_text);
        if(wrong_key || joined)u.wifi_requested_ssid[0]=0;
    }
    if(has_call && !had_call){u.return_page=u.page;render(CALL);return;}
    if(has_call && u.page==CALL && call_layout_changed()){render(CALL);return;}
    if(!has_call && had_call && u.page==CALL){
        Page destination=was_ringing?u.return_page:HOME;
        if(u.return_page==ROOM || u.return_page==ROOM_FORM)destination=ROOM;
        if(destination==WIFI_EDIT)destination=WIFI;
        if(destination==VIDEO_ALARM)destination=VIDEO_MONITOR;
        if(destination==CALL || (owner_changed && (destination==CONTACT || destination==CONTACTS)))destination=HOME;
        render(destination);
        if(!was_ringing)notify("通话已结束");
        return;
    }
    if(started_ai && u.wakeword.requested && u.wakeword.triggered){render(HOME);return;}
    if((bind_enter || (grant_changed && u.page==BIND && !binding_completed)) &&
       !has_call && u.page!=WIFI_EDIT){render(BIND);return;}
    if(u.page==BIND && binding_completed){render(HOME);notify("设备绑定成功");return;}
    if(owner_changed && (u.page==CONTACT || u.page==CONTACTS)){render(CONTACTS);return;}
    if(u.page==CONTACT && recheck_contact && app.bound && app.live.online && !app.contacts_loading){
        const AppUiContact *current=selected_contact(&app);
        if(!current){memset(&u.selected,0,sizeof(u.selected));render(CONTACTS);return;}
        u.shown_book=app.live.contacts_generation;
        if(memcmp(&u.selected,current,sizeof(*current))){u.selected=*current;render(CONTACT);return;}
    }
    if(u.page==CONTACT && permissions_changed){render(CONTACT);return;}
    if(u.page==STATUS){
        xiaotai_ui_ota_snapshot_t ota;
        if(companion_ota_read(&ota) && ota.revision!=u.ota_revision){render(STATUS);return;}
    }
    if(pointer_busy())return;
    if(u.page==WECHAT_GUIDE){resume_wechat_guide();return;}
    if(u.page==WIFI && u.aps_dirty && !u.wifi_forget_sheet){
        lv_coord_t y=lv_obj_get_scroll_y(u.body);
        bool has_notice=!lv_obj_has_flag(u.toast,LV_OBJ_FLAG_HIDDEN) && u.notice_until>ui_platform_millis();
        render(WIFI);
        if(has_notice){text_if_changed(u.toast,u.notice);visible(u.toast,true);}
        if(y>0){
            lv_obj_update_layout(u.body);
            lv_coord_t bottom=lv_obj_get_scroll_bottom(u.body);
            if(bottom>0)lv_obj_scroll_to_y(u.body,y<bottom?y:bottom,LV_ANIM_OFF);
        }
    }else if(((u.page==CONTACTS || u.page==VIDEO_ALARM) && u.contacts_dirty)||(u.page==ROOM && u.room_dirty))render(u.page);
    if(u.wifi_forget_pending && (net.forget_generation!=u.wifi_forget_generation || net.state==APP_NETWORK_STOPPED)){
        u.wifi_forget_pending=false;
        wifi_forget_response(net.forget_generation!=u.wifi_forget_generation?net.forget_result:-ESHUTDOWN);
    }
}

static uint64_t previous;
int app_ui_start(const xiaotai_ui_surface_t *surface, const xiaotai_live_display_t *input)
{
    memset(&u, 0, sizeof(u));
    if(!lv_is_initialized())lv_init();
    int rc=ui_platform_open(surface,input);
    if(!rc){
        panel_companion_read(&(AppUiRead){.state=&u.app,.network=&u.net});
        if(!load_directory(&u.app)){u.app.contact_count=0;u.app.contacts_loading=1;}
        u.recognition_error=panel_companion_read(
            &(AppUiRead){.wake=&u.wakeword,.recognition=&u.recognition})<0;
        u.return_page=u.app.phase==APP_UI_BINDING?BIND:HOME;
        render(u.app.session==APP_UI_CALL || u.app.session==APP_UI_WECHAT ? CALL : u.return_page);
    }

    if (rc) fprintf(stderr, "UI unavailable: %s\n", ui_platform_error());
    previous = ui_platform_millis();
    return rc;
}

unsigned app_ui_tick(void)
{
    uint64_t now=ui_platform_millis();uint64_t delta=now-previous;previous=now;
#if !LV_TICK_CUSTOM
    if(delta)lv_tick_inc((uint32_t)(delta>1000?1000:delta));
#else
    (void)delta;
#endif
    if(now-u.last_snapshot>=200){
        u.last_snapshot=now;
        update_snapshot();
        refresh(false);
    }else if(u.header_ai && u.header_ai_key==2){
        refresh_ai_vision_at(now);
    }
    if(u.ptt_generation && !u.ptt && now>=u.ptt_retry_at)release_room_press();
    refresh_call_video(now);
    lv_timer_handler();
    present_call_video();
    process_home_swipe();
    unsigned wait_ms=20u;
    if(u.page==CALL && u.video_view && u.app.connected){
        /* The video poll interval includes time spent drawing this frame.
         * Yield even after a slow flush so audio and input keep running. */
        uint64_t elapsed=ui_platform_millis()-now;
        wait_ms=elapsed<VIDEO_UI_POLL_MS?VIDEO_UI_POLL_MS-(unsigned)elapsed:1u;
    }
    return wait_ms;
}

void app_ui_stop(void)
{
    panel_monitor(UI_MONITOR_RECOGNITION_PAGE,0);
    if(u.page==VIDEO_MONITOR || u.page==VIDEO_ALARM)panel_monitor(UI_MONITOR_VISION_LEAVE,0);
    stop_ptt();
    if((u.page==ROOM || u.page==ROOM_FORM) && u.room_context_bound &&
       !room_target(u.room_action_generation,XIAOTAI_UI_ROOM_DISCONNECT))
        submit(XIAOTAI_UI_ROOM_DISCONNECT,u.room_action_generation,0,0);
    clear_password();release_call_video();ui_expression_destroy();
    ui_platform_close();u.screen=NULL;
}
