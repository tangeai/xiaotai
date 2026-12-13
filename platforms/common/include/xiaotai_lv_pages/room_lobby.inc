        (void)make_label(screen, XIAOTAI_UI_ROOM_HINT, 18, 88, 284, lv_color_hex(0x91B0BC));
        (void)make_button(screen, "无密码创建", XT_ROOM_OPEN_XYWH, ACTION_ROOM_CREATE);
        (void)make_button(screen, "有密码创建", XT_ROOM_PRIVATE_XYWH,
                          ACTION_ROOM_CREATE_PASSWORD);
        (void)make_button(screen, "加入房间", XT_ROOM_JOIN_XYWH, ACTION_ROOM_JOIN);
