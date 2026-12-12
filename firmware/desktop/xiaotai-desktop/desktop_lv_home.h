#pragma once
#include "icon_small.h"

/* Port the compact touch board view. All pointers are UI-thread-only and
 * belong to the current display tree. No network calls from LVGL callbacks. */
static lv_obj_t *s_state,*s_face,*s_date,*s_clock,*s_header_title,*s_activity,*s_hint,*s_subtitle;
static lv_obj_t *s_wifi_signal,*s_wifi_signal_bars[4],*s_ai_history_panel,*s_ai_history_label;
static lv_obj_t *s_recognition_label,*s_recognition_result;
static bool s_hint_visible,s_header_has_back;
static ui_page_t s_page;
static lv_color_t face_pixels[220*108];
static const lv_font_t *product_ui_font(void) { return &XIAOTAI_PRODUCT_FONT; }
static const lv_font_t *product_symbol_font(void) { return &lv_font_montserrat_14; }
static lv_obj_t *make_label(lv_obj_t *root,const char *label,int x,int y,int w,lv_color_t color)
{
    return xt_page_label(root,label,x,y,w,color,product_ui_font());
}
static void set_bg(lv_obj_t *obj,lv_color_t color)
{
    lv_obj_set_style_bg_color(obj,color,0);
    lv_obj_set_style_bg_opa(obj,LV_OPA_COVER,0);
    lv_obj_set_style_border_width(obj,0,0);
}

static void create_expression_face(lv_obj_t *root,int x,int y)
{
    s_face=lv_canvas_create(root);
    lv_canvas_set_buffer(s_face,face_pixels,220,108,LV_IMG_CF_TRUE_COLOR);
    lv_obj_set_pos(s_face,x,y);
    lv_canvas_fill_bg(s_face,lv_color_hex(COL_BG),LV_OPA_COVER);
}

static void paint_expression(desktop_expression_geometry_t g,uint32_t columns)
{
    lv_draw_rect_dsc_t d;
    lv_draw_rect_dsc_init(&d);
    d.bg_color=lv_color_hex(g.color);
    d.bg_opa=LV_OPA_COVER;
    d.radius=g.eye_radius;
    lv_canvas_draw_rect(s_face,g.left_x,g.left_y,g.left_w,g.left_h,&d);
    lv_canvas_draw_rect(s_face,g.right_x,g.right_y,g.right_w,g.right_h,&d);
    if (!g.dot_mouth) {
        d.radius=g.mouth_radius;
        lv_canvas_draw_rect(s_face,g.mouth_x,g.mouth_y,g.mouth_w,g.mouth_h,&d);
    } else {
        xt_dot_mouth(face_pixels,220,COL_BG,columns,g.mouth_x,g.mouth_y);
    }
}

/* SDL checks down/up and focus before dispatch. Take hit regions from the
 * actual LVGL objects so the desktop cannot drift from the board layout. */
static struct {
    ui_state_t *ui;
    bool ai, wechat;
} touch_port;

static void bind_touch(lv_obj_t *obj,ui_action_t intent)
{
    lv_obj_update_layout(obj);
    bool enabled=intent==ACT_WECHAT_QUICK ? touch_port.wechat :
                 intent!=ACT_HOME_TAP_FACE || touch_port.ai;
    register_hit(touch_port.ui,lv_obj_get_x(obj),lv_obj_get_y(obj),
                 lv_obj_get_width(obj),lv_obj_get_height(obj),intent,enabled);
    if (!enabled && intent==ACT_WECHAT_QUICK) lv_obj_add_state(obj,LV_STATE_DISABLED);
}
#define CONFIG_IDF_TARGET_ESP32S3 1
#define ACTION_WECHAT_QUICK ACT_WECHAT_QUICK
#define ACTION_MENU ACT_MENU
#define ACTION_AI_BACK ((product_action_t)ACT_AI_BACK)
/* Aquarium repositions the back object before registering its final bounds. */
#define XT_CLICK(obj,handler,data) do { if (handler(data)!=ACT_AQUARIUM_BACK) bind_touch(obj,handler(data)); } while (0)
#define on_action(data) ((ui_action_t)(uintptr_t)(data))
#define on_home_tap(data) ACT_HOME_TAP_FACE
#define on_page_indicator(data) ACT_HOME_TOGGLE_CLOCK
#include "xiaotai_lv_shortcuts.inc"
#include "xiaotai_lv_header.inc"
#include "xiaotai_lv_home.inc"
#undef on_page_indicator
#undef on_home_tap
#undef on_action
#undef XT_CLICK
#undef ACTION_AI_BACK
#undef ACTION_MENU
#undef ACTION_WECHAT_QUICK
#undef CONFIG_IDF_TARGET_ESP32S3

static void update_header(const desktop_ui_gate_input_t *gate)
{
    desktop_wifi_indicator_t wifi=desktop_ui_wifi_indicator(gate);
    lv_obj_set_style_text_color(s_wifi_signal_bars[0],lv_color_hex(
        wifi==DESKTOP_WIFI_ONLINE ? COL_WIFI_ON :
        wifi==DESKTOP_WIFI_CONNECTING ? COL_WIFI_WAIT : COL_WIFI_OFF),0);
    time_t now=desktop_clock_now();
    struct tm lt={0};
#if defined(_WIN32)
    localtime_s(&lt,&now);
#else
    localtime_r(&now,&lt);
#endif
    char buf[32];
    strftime(buf,sizeof(buf),"%H:%M",&lt);
    lv_label_set_text(s_clock,buf);
    if (s_page==PAGE_HOME_CLOCK) {
        panel_time=s_face;
        panel_date=s_date;
        lv_label_set_text(s_face,buf);
        strftime(buf,sizeof(buf),"%Y-%m-%d",&lt);
        lv_label_set_text(s_date,buf);
    }
}
