    s_call_peer_label = make_label(screen, "未知联系人", 35, 66, 250,
                                   lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(s_call_peer_label, LV_TEXT_ALIGN_CENTER, 0);
    s_call_status_label = make_label(screen, "语音通话中", 90, 104, 140,
                                      lv_color_hex(0x72DEF8));
    lv_obj_set_style_text_align(s_call_status_label, LV_TEXT_ALIGN_CENTER, 0);
    s_call_accept_button = make_button(screen, "接听", XT_CALL_ACCEPT_XYWH,
                                       ACTION_CALL_ACCEPT);
    lv_obj_set_style_bg_color(s_call_accept_button, lv_color_hex(0x2D8A62), 0);
    s_call_reject_button = make_button(screen, "拒绝", XT_CALL_REJECT_XYWH,
                                       ACTION_CALL_REJECT);
    lv_obj_set_style_bg_color(s_call_reject_button, lv_color_hex(0xB64252), 0);
    s_call_mute_button = make_button(screen, "麦克风已开", 48, 161, 116, 62,
                                     ACTION_CALL_MUTE);
    lv_obj_set_style_radius(s_call_mute_button, LV_RADIUS_CIRCLE, 0);
    s_call_hangup_button = make_button(screen, "挂断", 176, 161, 62, 62,
                                       ACTION_CALL_HANGUP);
    lv_obj_set_style_bg_color(s_call_hangup_button, lv_color_hex(0xB64252), 0);
    lv_obj_set_style_radius(s_call_hangup_button, LV_RADIUS_CIRCLE, 0);
