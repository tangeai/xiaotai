    const char *steps[] = {XIAOTAI_UI_BIND_URL, XIAOTAI_UI_BIND_ACCOUNT,
                           XIAOTAI_UI_BIND_ENTER};
    for (unsigned i = 0; i < 3U; ++i) {
        lv_obj_t *step = make_label(screen, steps[i], XT_BIND_STEP_XYW(i),
                                    lv_color_hex(i == 0U ? 0x72DEF8 : 0xFFFFFF));
        lv_obj_set_style_text_align(step, LV_TEXT_ALIGN_CENTER, 0);
    }
    lv_obj_t *code_panel = lv_obj_create(screen);
    lv_obj_set_pos(code_panel, 20, 120);
    lv_obj_set_size(code_panel, 280, 66);
    set_bg(code_panel, lv_color_hex(0x173B49));
    lv_obj_set_style_radius(code_panel, 12, 0);
    lv_obj_clear_flag(code_panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(code_panel, LV_OBJ_FLAG_CLICKABLE);
    /* Draw at actual widget coordinates after board layout scaling. */
    lv_obj_add_event_cb(code_panel, binding_code_draw, LV_EVENT_DRAW_MAIN, NULL);
