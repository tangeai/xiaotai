    lv_obj_t *result = make_label(screen,
                                  s_call_result[0] == '\0'
                                      ? "通话已结束" : s_call_result,
                                  XT_CALL_RESULT_XYW, lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(result, LV_TEXT_ALIGN_CENTER, 0);
    (void)make_label(screen, "即将返回首页", XT_CALL_RETURN_XYW,
                     lv_color_hex(0x72DEF8));
