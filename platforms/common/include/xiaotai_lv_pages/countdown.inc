    xiaotai_binding_countdown_text(countdown, sizeof(countdown), s_binding_displayed_seconds);
    s_binding_countdown_label = make_label(screen, countdown, 8, 191, 304,
                                          lv_color_hex(0x72DEF8));
    lv_obj_set_style_text_align(s_binding_countdown_label, LV_TEXT_ALIGN_CENTER, 0);
