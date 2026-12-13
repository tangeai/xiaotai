    (void)make_label(screen, XIAOTAI_UI_ROOM_LEAVE_QUESTION,
                     24, 58, 272, lv_color_hex(0xFFFFFF));
    (void)make_label(screen, XIAOTAI_UI_ROOM_LEAVE_BODY,
                     24, 102, 272, lv_color_hex(0xBFE9F3));
    (void)make_label(screen, XIAOTAI_UI_ROOM_LEAVE_DETAIL,
                     24, 126, 272, lv_color_hex(0xBFE9F3));
    (void)make_button(screen, "取消", XT_ROOM_CANCEL_XYWH, ACTION_ROOM_LEAVE_CANCEL);
    lv_obj_t *confirm = make_button(screen, "退出房间", XT_ROOM_CONFIRM_XYWH,
                                    ACTION_ROOM_LEAVE_CONFIRM);
    lv_obj_set_style_bg_color(confirm, lv_color_hex(0x963E4B), 0);
