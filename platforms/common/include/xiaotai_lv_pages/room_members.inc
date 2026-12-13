    s_room_code_label = make_label(screen, "", 18, 34, 284, lv_color_hex(0xFFFFFF));
    s_room_online_label = make_label(screen, "", 18, 56, 88, lv_color_hex(0xBFE9F3));
    s_room_status_label = make_label(screen, "", 114, 56, 188, lv_color_hex(0xBFE9F3));
    lv_obj_set_height(s_room_status_label, 22);
    lv_label_set_long_mode(s_room_status_label, LV_LABEL_LONG_SCROLL);
    s_room_members_caption = make_label(screen, "房间成员", 18, 78, 284, lv_color_hex(0xBFE9F3));
    for (unsigned row = 0; row < 3U; ++row) {
        const lv_coord_t y = 100 + row * 22;
        s_room_member_labels[row] = make_label(screen, "", 30, y, 182, lv_color_hex(0x91B0BC));
        lv_obj_set_height(s_room_member_labels[row], 22);
        lv_label_set_long_mode(s_room_member_labels[row], LV_LABEL_LONG_DOT);
        s_room_member_status_labels[row] = make_label(screen, "", 220, y, 70,
                                                      lv_color_hex(0x91B0BC));
    }
    s_room_page_label = make_label(screen, "", 90, 167, 140, lv_color_hex(0x91B0BC));
    s_room_previous_button = make_button(screen, "<", 12, 166, 64, 24, ACTION_ROOM_PREVIOUS);
    s_room_next_button = make_button(screen, ">", 244, 166, 64, 24, ACTION_ROOM_NEXT);
    (void)make_button(screen, "退出房间", XT_ROOM_EXIT_XYWH, ACTION_ROOM_LEAVE);
    s_room_ptt_button = make_button(screen, "按住说话", XT_ROOM_PTT_XYWH, ACTION_ROOM);
    s_room_connecting_label = make_label(screen, "正在连接…", 164, 194, 148,
                                        lv_color_hex(0x72DEF8));
