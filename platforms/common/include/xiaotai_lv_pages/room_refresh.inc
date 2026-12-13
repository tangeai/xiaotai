    char line[96];
    (void)snprintf(line, sizeof(line), "房间号  %s%s", room->room_code,
                   room->room_password_set ? "  |  有密码" : "");
    label_set_text_if_changed(s_room_code_label, line);
    (void)snprintf(line, sizeof(line), "在线 %u 人", room->room_online_count);
    label_set_text_if_changed(s_room_online_label, line);
    (void)snprintf(line, sizeof(line), "%s", room->room_message);
    // Keep the message on one scrolling row even if the server sends a newline.
    for (char *p = line; *p != '\0'; ++p) {
        if (*p == '\r' || *p == '\n') *p = ' ';
    }
    label_set_text_if_changed(s_room_status_label, line);
    const unsigned per_page = 3U;
    unsigned pages = room->room_member_count == 0U ? 1U :
        (room->room_member_count + per_page - 1U) / per_page;
    if (s_room_members_page >= pages) s_room_members_page = (uint8_t)(pages - 1U);
    unsigned first = s_room_members_page * per_page;
    for (unsigned row = 0; row < per_page; ++row) {
        unsigned index = first + row;
        bool present = index < room->room_member_count;
        const char *name = row == 0U ? "等待成员同步" : "";
        if (present) {
            name = room->room_members[index].self ? "本机" : room->room_members[index].id;
            label_set_text_if_changed(s_room_member_status_labels[row],
                room->room_members[index].speaking ? "正在说话" : "未发言");
        }
        // LVGL inserts dots into the label buffer. Compare the original ID
        // so long names don't trigger a new layout on every room tick.
        if (strcmp(s_room_member_text[row], name) != 0) {
            (void)snprintf(s_room_member_text[row], sizeof(s_room_member_text[row]), "%s", name);
            label_set_text_if_changed(s_room_member_labels[row], name);
        }
        set_object_visible(s_room_member_labels[row],
            present || (row == 0U && room->room_member_count == 0U));
        set_object_visible(s_room_member_status_labels[row], present);
    }
    bool partial = room->room_online_count > room->room_member_count;
    if (pages > 1U) {
        (void)snprintf(line, sizeof(line), "%u/%u 页",
                      (unsigned)s_room_members_page + 1U, pages);
    } else {
        (void)snprintf(line, sizeof(line), "%s",
                      room->room_member_count == 0U ? "等待成员同步" :
                      partial ? "成员列表同步中" : XIAOTAI_UI_ROOM_ALL_MEMBERS);
    }
    label_set_text_if_changed(s_room_page_label, line);
    if (partial && room->room_member_count > 0U)
        (void)snprintf(line, sizeof(line), "房间成员（显示 %u/%u 人）",
                      room->room_member_count, room->room_online_count);
    else (void)snprintf(line, sizeof(line), "房间成员");
    label_set_text_if_changed(s_room_members_caption, line);
    set_object_visible(s_room_previous_button, pages > 1U);
    set_object_visible(s_room_next_button, pages > 1U);
    if (s_room_members_page == 0U)
        lv_obj_add_state(s_room_previous_button, LV_STATE_DISABLED);
    else lv_obj_clear_state(s_room_previous_button, LV_STATE_DISABLED);
    if ((unsigned)s_room_members_page + 1U >= pages)
        lv_obj_add_state(s_room_next_button, LV_STATE_DISABLED);
    else lv_obj_clear_state(s_room_next_button, LV_STATE_DISABLED);
    bool joined = room->room_phase == STARTER_ROOM_JOINED;
    label_set_text_if_changed(s_room_connecting_label,
        room->room_phase == STARTER_ROOM_ERROR ? "连接失败，请重新进入" :
        room->room_phase == STARTER_ROOM_ASSIGNED ? "房间已保留" : "正在连接…");
    set_button_text(s_room_ptt_button, room->room_ptt ? "松开停止" : "按住说话");
    set_object_visible(s_room_ptt_button, joined);
    set_object_visible(s_room_connecting_label, !joined);
