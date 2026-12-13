    char shown[16] = "";
    size_t used = strlen(s_room_input);
    if (code) (void)snprintf(shown, sizeof(shown), "%s", s_room_input);
    else { for (size_t i = 0; i < used; ++i) shown[i] = '*'; }
    lv_obj_t *value = make_label(screen, shown[0] ? shown : "-", 80, 34, 160,
                                 lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(value, LV_TEXT_ALIGN_CENTER, 0);
    static const char *digits[10] = {"0","1","2","3","4","5","6","7","8","9"};
#if XIAOTAI_PRODUCT_FONT_SIZE == 16
    const int key_x = 14, key_y = 59, step_x = 98, step_y = 40;
    const int key_w = 92, key_h = 36;
    const int hint_y = 218;
#else
    const int key_x = 58, key_y = 61, step_x = 70, step_y = 42;
    const int key_w = 62, key_h = 34;
    const int hint_y = 223;
#endif
    for (unsigned i = 1; i <= 9U; ++i) {
        unsigned col = (i - 1U) % 3U, row = (i - 1U) / 3U;
        (void)make_button(screen, digits[i], key_x + col * step_x, key_y + row * step_y,
                          key_w, key_h, (product_action_t)(ACTION_ROOM_DIGIT_BASE + i));
    }
    (void)make_button(screen, "删除", key_x, key_y + 3 * step_y,
                      key_w, key_h, ACTION_ROOM_INPUT_DELETE);
    (void)make_button(screen, "0", key_x + step_x, key_y + 3 * step_y,
                      key_w, key_h, ACTION_ROOM_DIGIT_BASE);
    (void)make_button(screen, "确定", key_x + 2 * step_x, key_y + 3 * step_y,
                      key_w, key_h, ACTION_ROOM_INPUT_SUBMIT);
    s_room_input_feedback_label = make_label(screen, "", 24, hint_y, 272,
                                             lv_color_hex(0xB8D4E0));
