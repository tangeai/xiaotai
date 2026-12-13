    set_object_visible(s_call_accept_button, incoming && !ending);
    set_object_visible(s_call_reject_button, incoming && !ending);
    set_object_visible(s_call_mute_button, active && !incoming && !ending);
    set_object_visible(s_call_hangup_button, !incoming && !ending);
    set_button_text(s_call_mute_button, muted ? "麦克风已关" : "麦克风已开");
    set_button_text(s_call_hangup_button, "挂断");
    lv_obj_set_pos(s_call_mute_button, 48, 161);
    lv_obj_set_size(s_call_mute_button, 116, 62);
    lv_obj_set_pos(s_call_hangup_button, 176, 161);
    lv_obj_set_size(s_call_hangup_button, 62, 62);
    if (!active && !incoming && !ending) {
        set_button_text(s_call_hangup_button, "取消");
        lv_obj_set_pos(s_call_hangup_button, 129, 158);
        lv_obj_set_size(s_call_hangup_button, 62, 62);
    }
