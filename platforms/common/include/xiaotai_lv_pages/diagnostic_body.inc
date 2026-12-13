    lv_obj_t *panel = lv_obj_create(screen);
    s_diagnostics_panel = panel;
    lv_obj_set_pos(panel, 8, 74);
    lv_obj_set_size(panel, 304, 154);
    lv_obj_set_style_pad_all(panel, 4, 0);
    lv_obj_set_scroll_dir(panel, LV_DIR_VER);
    set_bg(panel, lv_color_hex(HOME_BACKGROUND_COLOR));
    s_diagnostics_label = make_label(panel, "", 0, 0, 280, lv_color_hex(0xFFFFFF));
