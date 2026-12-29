"""Air-specific extensions applied only in the staged HM copy."""
from hm_hooks import patch

BACK_BUFFER = """
/* There is one producer (Air video worker). A clean back buffer cannot
 * become the display buffer until that worker publishes it under the lock.
 * GUI consumption swaps pointers, never pixels. A pending clear has no data. */
static uint32_t air_frame_session;
uint16_t *air_video_back_buffer(void)
{
    tirtc_ui_platform_lock();
    uint16_t *back = frame_dirty && pending_w && pending_h ? NULL : pending_frame;
    tirtc_ui_platform_unlock();
    return back;
}
static void air_reset_picture(bool allow_new)
{
    frame_w = frame_h = 0;
    if (!allow_new || !air_frame_session || air_frame_session != ui_state.call_session_id)
        frame_dirty = false;
}
"""

PRESENTER = r"""
/* The native video rectangle belongs to the GUI task. LVGL draws the page
 * and controls, the application sends the completed video window exactly
 * once, after LVGL. Partial updates that touch the image request a repaint;
 * a repaint of the same sequence is never counted as a new frame. */
static bool air_damage;
void air_video_damage(void) { air_damage = true; }
__attribute__((noinline)) bool air_call_controls_visible(void)
{
    return ui_page == TIRTC_PAGE_CALL && mute_button && camera_button && hangup_button &&
           !lv_obj_has_flag(mute_button, LV_OBJ_FLAG_HIDDEN) &&
           !lv_obj_has_flag(camera_button, LV_OBJ_FLAG_HIDDEN) &&
           !lv_obj_has_flag(hangup_button, LV_OBJ_FLAG_HIDDEN);
}
void air_video_after_gui(void)
{
    if ((!air_damage && frame_seq == lcd_frame_seq) || !frame_w || !frame_h ||
        ui_page != TIRTC_PAGE_CALL || ui_state.call_type != TIRTC_CALL_VIDEO ||
        ui_state.call_state != TIRTC_CALL_CONNECTED || !preview_image ||
        page_waiting_flush || page_retry_refresh || needs_render || asleep ||
        lv_obj_has_flag(lv_obj_get_parent(preview_image), LV_OBJ_FLAG_HIDDEN) ||
        video_overlay_visible(lv_layer_top()) || video_overlay_visible(lv_layer_sys()) ||
        !air_call_current(true) || !air_call_controls_visible()) return;
    const bool fresh = frame_seq != lcd_frame_seq;
    if (frame_w == 320 && frame_h == 240) {
        if (!tirtc_port_present_call_video(frame, false)) return;
    } else if (!air_video_window(frame, frame_w, frame_h)) return;
    air_damage = false;
    if (fresh) {
        lcd_frame_seq = frame_seq;
        air_frame_shown();
        tirtc_ui_platform_lock();
        ++video_stats.lcd_frames;
        tirtc_ui_platform_unlock();
    }
}
#endif

static void apply_frame(void)
{
    if (!preview_image) return;
    bool show = frame_w && frame_h && ui_state.call_type == TIRTC_CALL_VIDEO &&
                ui_state.call_state == TIRTC_CALL_CONNECTED;
    if (show && toast && !lv_obj_has_flag(toast, LV_OBJ_FLAG_HIDDEN) &&
        !strcmp(lv_label_get_text(toast), "正在发起呼叫")) visible(toast, false);
    visible(preview_empty, !show);
    if (!show) lv_obj_invalidate(lv_obj_get_parent(preview_image));
    air_damage = true;
}
"""

def patch_views(root):
    page = root / 'ui/tirtc_ui.c'
    old = page.read_text(encoding='utf8')
    # Air builds only the compact, direct, non-square branch.
    start = old.index('static bool present_call_view(bool square)\n{')
    end = old.index('#if TIRTC_VIDEO_COMPACT_LAYOUT_ENABLE\nstatic void compact_call_layout',start)
    section = old[start:end]
    if 'lv_img_cache_invalidate_src(&preview_descriptor);' not in section:
        raise ValueError('Review the HM video presenter')
    patch(page, [
        (section, PRESENTER),
        # Make initial and updated labels identical. On the narrower
        # peer-call rail the same four glyphs wrap as two centred rows.
        ('video ? "关麦" : "关闭麦克风", video ? 264', 'video ? "关麦克风" : "关闭麦克风", video ? 264'),
        ('video ? "关像" : "关摄像头", video ? 264', '"关摄像头", video ? 264'),
        ('ui_state.mic_enabled ? (video ? "关麦" : "关闭麦克风") : (video ? "开麦" : "开启麦克风")',
         'ui_state.mic_enabled ? (video ? "关麦克风" : "关闭麦克风") : (video ? "开麦克风" : "开启麦克风")'),
        ('''        const bool short_camera_label = video && !wx_square_call_video();
        const char *camera_label = short_camera_label ?
            (ui_state.video_enabled ? "关像" : "开像") :
            (ui_state.video_enabled ? "关摄像头" : "开摄像头");''',
         '''        const char *camera_label = ui_state.video_enabled ? "关摄像头" : "开摄像头";'''),
        ('static uint16_t frame_storage[2][FRAME_W * FRAME_H]', 'static uint16_t frame_storage[2][320u * 320u]'),
        ('w > FRAME_W || h > FRAME_H) return -2;',
         '''w > FRAME_W ||
        (h > FRAME_H && !(pixels == pending_frame && w == h && w == air_wx_view_side()))) return -2;'''),
        ('''#if TIRTC_F9_WX_SQUARE_VIDEO
    return ui_state.call_wechat;
#else
    return false;
#endif''','''    return ui_state.call_wechat;'''),
        ('visible(call_status, !active && !incoming);',
         'visible(call_status, !incoming && (!active || wx_square_call_video()));'),
        ('lv_obj_set_pos(call_status, 16, video ? 106 : 116);',
         '''if (active && wx_square_call_video()) {
        lv_obj_set_pos(call_status, 222, 12);
        lv_obj_set_width(call_status, 88);
    } else {
        lv_obj_set_pos(call_status, 16, video ? 106 : 116);
        lv_obj_set_width(call_status, 288);
    }'''),
        ('if (active && (!ui_state.call_message[0] || !strcmp(ui_state.call_message, "通话中"))) {',
         '''if (active && video && wx_square_call_video()) {
                snprintf(status, sizeof(status), "%02lu:%02lu",
                         (unsigned long)ui_state.call_seconds/60,
                         (unsigned long)ui_state.call_seconds%60);
            } else if (active && (!ui_state.call_message[0] || !strcmp(ui_state.call_message, "通话中"))) {'''),
        ('''ui_panel(ui_screen, TIRTC_WX_VIDEO_VIEW_X, TIRTC_WX_VIDEO_VIEW_Y,
                     TIRTC_WX_VIDEO_VIEW_SIZE, TIRTC_WX_VIDEO_VIEW_SIZE, false)''',
         '''ui_panel(ui_screen, (320-air_wx_view_side())/3, (320-air_wx_view_side())*3/8,
                     (air_wx_view_side()*2+2)/3, air_wx_view_side()*3/4, false)'''),
        ('void ui_notice(const char *message)\n{',
         '''/* A transient notice fits above the video. It must not freeze the
 * display for its 2400 ms lifetime. Other overlays stay exclusive. */
static bool air_notice_compact;
static void air_notice_position(bool compact)
{
    if (!toast) return;
    const bool strip = compact && ui_state.call_wechat;
    lv_obj_set_x(toast, strip ? 220 : 8);
    lv_obj_set_width(toast, strip ? 92 : 304);
    air_notice_compact=compact;
    lv_obj_set_y(toast, strip ? 9 : compact ? 1 : 42);
    lv_obj_set_style_pad_all(toast, compact ? 4 : 8, 0);
    lv_obj_set_height(toast, compact ? 26 : LV_SIZE_CONTENT);
    lv_label_set_long_mode(toast, compact ? LV_LABEL_LONG_DOT : LV_LABEL_LONG_WRAP);
}
void ui_notice(const char *message)
{'''),
        ('    text_if_changed(toast, message); visible(toast, true); lv_obj_move_foreground(toast);',
         '''    air_notice_position(ui_page == TIRTC_PAGE_CALL &&
        ui_state.call_type == TIRTC_CALL_VIDEO && ui_state.call_state == TIRTC_CALL_CONNECTED);
    text_if_changed(toast, message); visible(toast, true); lv_obj_move_foreground(toast);'''),
        ('        if (!lv_obj_has_flag(lv_obj_get_child(layer, (int32_t)i), LV_OBJ_FLAG_HIDDEN))',
         '''        lv_obj_t *obj=lv_obj_get_child(layer,(int32_t)i);
        if (obj == toast && air_notice_compact) continue;
        if (!lv_obj_has_flag(obj, LV_OBJ_FLAG_HIDDEN))'''),
        ('        bool show_changed = lv_obj_has_flag(canvas, LV_OBJ_FLAG_HIDDEN) == active;',
         '''        air_notice_position(active);
        bool show_changed = lv_obj_has_flag(canvas, LV_OBJ_FLAG_HIDDEN) == active;'''),
        ('static lv_img_dsc_t preview_descriptor;', ''),
        ('#include "hm_touch.h"', '#include "hm_touch.h"\n#include "air_port.h"'),
        ('#if TIRTC_CALL_MEDIA_DIAGNOSTICS\nint tirtc_ui_publish_call_frame(',
         BACK_BUFFER + '#if TIRTC_CALL_MEDIA_DIAGNOSTICS\nint tirtc_ui_publish_call_frame('),
        ('    if (pixels) memcpy(pending_frame, pixels, (size_t)w * h * sizeof(*pixels));',
         '''    air_frame_session = pixels && call_live && pending_call.type == TIRTC_CALL_VIDEO ?
                        pending_call.session_id : 0U;
    if (pixels && pixels != pending_frame) {
        /* Compatibility publishers provide ordinary landscape RGB565. */
        if (call_live && pending_call.wechat) {
            const unsigned side=air_wx_view_side();
            air_square_view(pending_frame,pixels,w,h,false,side);
            w=side; h=side;
        } else {
            air_video_fit(pending_frame,pixels,w,h,false);
            w=320; h=240;
        }
    }
    air_video_latch(pixels != NULL && pixels == pending_frame);'''),
        ('frame_w = frame_h = 0; frame_dirty = false; frame_changed = true;',
         'air_reset_picture(new_session && ui_state.call_state == TIRTC_CALL_CONNECTED); frame_changed = true;'),
        ('frame_w=frame_h=0; frame_dirty=false; frame_changed=true;',
         'air_reset_picture(session_diff && pending_call.state == TIRTC_CALL_CONNECTED); frame_changed=true;'),
        ('frame_seq = pending_frame_seq;', 'frame_seq = pending_frame_seq;\n            air_video_consume();'),
        ('if (ui_state.ai_active || ai_pending.active) return;',
         'if (ui_state.ai_active) { air_face_interrupt(); return; }\n    if (ai_pending.active) return;'),
        ('const int controls_x = square ? TIRTC_WX_VIDEO_CONTROL_X : 264;',
         'const int controls_x = square ? 222 : 272;'),
        ('const int controls_w = square ? 60 : 48;', 'const int controls_w = square ? 88 : 44;'),
        ('const int controls_h = square ? 56 : 64;', 'const int controls_h = square ? 54 : 50;'),
        ('controls_x, square ? 22 : 8);', 'controls_x, square ? 40 : 30);'),
        ('controls_x, square ? 92 : 88);', 'controls_x, square ? 107 : 95);'),
        ('active ? (square ? 162 : 168) : 180);', 'active ? (square ? 174 : 160) : 180);'),
        ('''        /* Keep the image's rounded refresh clear of the controls. LVGL can
         * extend invalid areas by five pixels, then the LCD rounds X to32. */''',
         '        /* Logical bounds enclose the centred 320 x 240 physical window. */'),
        ('ui_panel(ui_screen, 0, 0, 256, 240, false);',
         'ui_panel(ui_screen, 53, 30, 214, 180, false);'),
        ('''#if !TIRTC_VIDEO_COMPACT_LAYOUT_ENABLE
        preview_empty = ui_label(canvas, "等待对方画面", 16, 100, 288, UI_MUTED);
        lv_obj_set_style_text_align(preview_empty, LV_TEXT_ALIGN_CENTER, 0);
#endif''',
         '''        preview_empty = ui_label(canvas, "等待对方画面", 0,
            wx_square_call_video() ? (int)air_wx_view_side()*3/8-10 : 80,
            wx_square_call_video() ? (int)air_wx_view_side()*2/3 : 214, UI_MUTED);
        lv_obj_set_style_text_align(preview_empty, LV_TEXT_ALIGN_CENTER, 0);
        visible(preview_image, false);'''),
    ])
    patch(root / "calls/tirtc_calls.c", [
        ('  if(s_phase==C_ACTIVE&&s_ui.type==TIRTC_CALL_VIDEO)generation=s_generation;',
         '''  /* The first JPEG can arrive inside subscribe/send_command. Only a
   * confirmed WeChat connection whose current video worker is running may
   * enqueue it. The UI still waits for CONNECTED to display any pixels. */
  bool subscribing = s_phase==C_CONFIRM && s_ui.wechat && s_peer_answered &&
                     s_video_started && !s_stop_requested && !s_lost;
  if((s_phase==C_ACTIVE || subscribing) && s_ui.type==TIRTC_CALL_VIDEO)generation=s_generation;'''),
        (' * Audio and video delivery still require C_ACTIVE and the matching handle. */',
         ' * A confirmed session may enqueue a JPEG during its subscribe call. */'),
        ('s_video_started=true;}', 'liot_rtos_enter_critical();s_video_started=true;liot_rtos_exit_critical();}'),
    ])
