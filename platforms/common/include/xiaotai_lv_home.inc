static void render_home(lv_obj_t *screen)
{
    render_header(screen, "小钛");
#ifdef XT_RECOGNITION
    render_recognition_switch(screen);
#endif
    if (s_page == PAGE_HOME_CLOCK) {
        xt_clock(screen,product_ui_font(),&s_face,&s_date);
    } else {
        create_expression_face(screen, 50, 38);
    }

    s_state = make_label(screen, "小钛在这儿", XT_HOME_STATE_XYW,
                         lv_color_hex(0xBFE9F3));
    lv_obj_set_style_text_align(s_state, LV_TEXT_ALIGN_CENTER, 0);
    s_recognition_label = make_label(screen, "", 16, 173, 236, lv_color_hex(0xEDFAFF));
    lv_obj_set_height(s_recognition_label, 22);
    lv_obj_set_style_text_align(s_recognition_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *result_viewport = lv_obj_create(screen);
    lv_obj_set_pos(result_viewport, 16, 196);
    lv_obj_set_size(result_viewport, 236, 22);
    lv_obj_clear_flag(result_viewport, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(result_viewport, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(result_viewport, 0, 0);
    lv_obj_set_style_pad_all(result_viewport, 0, 0);
    s_recognition_result = make_label(result_viewport, "", 0, 0, 236,
                                      lv_color_hex(0xEDFAFF));
    lv_obj_set_height(s_recognition_result, 22);
    lv_label_set_long_mode(s_recognition_result, LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(s_recognition_result, LV_OBJ_FLAG_HIDDEN);
    lv_label_set_long_mode(s_recognition_label, LV_LABEL_LONG_CLIP);
    lv_obj_add_flag(s_recognition_label, LV_OBJ_FLAG_HIDDEN);
#ifdef XT_RECOGNITION
    reset_recognition_view();
#endif
    s_subtitle = make_label(screen, "", 16, 177, 236, lv_color_hex(0xEDFAFF));
    /* Dynamic captions and controls use the same complete, selected font. */
    lv_obj_set_style_text_font(s_subtitle, product_ui_font(), 0);
    lv_obj_set_height(s_subtitle, 45);
    lv_label_set_long_mode(s_subtitle, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_subtitle, LV_TEXT_ALIGN_CENTER, 0);
    /* HOME_SUBTITLE_TRANSPARENT: subtitles belong to the home canvas. */
    lv_obj_set_style_bg_opa(s_subtitle, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(s_subtitle, 0, 0);
    lv_obj_add_flag(s_subtitle, LV_OBJ_FLAG_HIDDEN);

    s_hint = make_label(screen, "说“你好小钛”或点击 AI 聊天", 38, 145, 244,
                        lv_color_hex(0xDFF7FF));
    lv_obj_set_height(s_hint, 34);
    lv_obj_set_style_text_align(s_hint, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_bg_color(s_hint, lv_color_hex(0x0A1F28), 0);
    lv_obj_set_style_bg_opa(s_hint, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_hint, 1, 0);
    lv_obj_set_style_border_color(s_hint, lv_color_hex(0x326779), 0);
    lv_obj_set_style_radius(s_hint, 15, 0);
    lv_obj_set_style_pad_top(s_hint, 4, 0);
    if (!s_hint_visible) {
        lv_obj_add_flag(s_hint, LV_OBJ_FLAG_HIDDEN);
    }
    s_activity = make_label(screen, "", 62, 34, 196, lv_color_hex(0x72DEF8));
    lv_obj_set_style_text_align(s_activity, LV_TEXT_ALIGN_CENTER, 0);
    (void)make_label(screen, s_page == PAGE_HOME_FACE ? "●  ○" : "○  ●",
                     135, 218, 55, lv_color_hex(0x8A809F));
    lv_obj_t *indicator = lv_obj_create(screen);
    lv_obj_set_pos(indicator, 128, 218);
    lv_obj_set_size(indicator, 66, 22);
    lv_obj_set_style_bg_opa(indicator, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(indicator, 0, 0);
    XT_CLICK(indicator, on_page_indicator, NULL);
    (void)make_home_menu_button(screen);
    (void)make_home_wechat_button(screen);

    lv_obj_t *tap = lv_obj_create(screen);
    lv_obj_set_pos(tap, 12, 32);
#if XIAOTAI_PRODUCT_FONT_SIZE == 16
    /* This overlay is created last: keep it clear of enlarged shortcuts. */
    lv_obj_set_size(tap, 248, 160);
#else
    lv_obj_set_size(tap, 256, 160);
#endif
    lv_obj_set_style_bg_opa(tap, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(tap, 0, 0);
    XT_CLICK(tap, on_home_tap, NULL);
}

static void xt_render_ai_chat(lv_obj_t *screen, const char *phase, const char *history)
{
    (void)make_header_back_button(screen, ACTION_AI_BACK);
    s_state = make_label(screen, phase,
                         52, 10, 154, lv_color_hex(0x72DEF8));
    lv_label_set_long_mode(s_state, LV_LABEL_LONG_DOT);
    lv_obj_set_height(s_state, 22);
    render_header_status(screen);
    s_ai_history_panel = xt_ai_history(screen,40,188);
    s_ai_history_label = make_label(s_ai_history_panel,
                                    !history[0]
                                        ? "请说，我在听。" : history,
                                    4, 4, 266, lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_font(s_ai_history_label, product_ui_font(), 0);
}
