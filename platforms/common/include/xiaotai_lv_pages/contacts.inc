    for (uint8_t i = first; i < last; ++i) {
        const starter_product_contact_t *contact = &product.contacts[i];
        lv_obj_t *row = make_button(screen, "", 16,
                                    (lv_coord_t)(40 + (i - first) * 43),
                                    288, 37,
                                    (product_action_t)(ACTION_CONTACT_BASE + i));
        lv_obj_set_style_pad_all(row, 0, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_t *source_icon = lv_obj_create(row);
        lv_obj_set_pos(source_icon, 10, 8);
        lv_obj_set_size(source_icon, 20, 20);
        lv_obj_set_style_pad_all(source_icon, 0, 0);
        lv_obj_set_style_border_width(source_icon, 0, 0);
        set_bg(source_icon, contact->source == STARTER_CONTACT_WECHAT
                              ? lv_color_hex(0x55C98A) : lv_color_hex(0x72DEF8));
        lv_obj_set_style_radius(source_icon,
                                contact->source == STARTER_CONTACT_WECHAT
                                    ? 6 : 6, 0);
        lv_obj_clear_flag(source_icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        if (contact->source == STARTER_CONTACT_WECHAT) {
            /* Green double speech bubbles: compact WeChat source mark. */
            for (uint8_t bubble = 0; bubble < 2U; ++bubble) {
                lv_obj_t *mark = lv_obj_create(source_icon);
                lv_obj_set_size(mark, bubble == 0U ? 10 : 8, bubble == 0U ? 8 : 7);
                lv_obj_set_pos(mark, bubble == 0U ? 3 : 9, bubble == 0U ? 4 : 9);
                set_bg(mark, lv_color_hex(0xFFFFFF));
                lv_obj_set_style_radius(mark, LV_RADIUS_CIRCLE, 0);
                lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            }
        } else {
            /* Same robot mark used in the home header. */
            for (uint8_t eye_index = 0; eye_index < 2U; ++eye_index) {
                lv_obj_t *eye = lv_obj_create(source_icon);
                lv_obj_set_pos(eye, (lv_coord_t)(4 + eye_index * 9), 7);
                lv_obj_set_size(eye, 3, 5);
                set_bg(eye, lv_color_hex(0x07151C));
                lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
                lv_obj_clear_flag(eye, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            }
        }
        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, contact->name);
        lv_obj_set_style_text_font(name, product_ui_font(), 0);
        lv_obj_set_style_text_color(name, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_pos(name, 42, 7);
        lv_obj_set_width(name, 190);
        lv_obj_set_height(name, 22);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        if (contact->source != STARTER_CONTACT_WECHAT) {
            lv_obj_t *status = lv_obj_create(row);
            lv_obj_set_pos(status, 258, 14);
            lv_obj_set_size(status, 8, 8);
            set_bg(status, contact->online ? lv_color_hex(0x55D88A)
                                           : lv_color_hex(0x71808A));
            lv_obj_set_style_radius(status, LV_RADIUS_CIRCLE, 0);
            lv_obj_clear_flag(status, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        }
    }
    char page[12];
    (void)snprintf(page, sizeof(page), "%u/%u",
                   (unsigned)s_contacts_page + 1U, (unsigned)page_count);
    lv_obj_t *previous = make_button(screen, "上一页", XT_CONTACT_PREVIOUS_XYWH,
                                     ACTION_CONTACTS_PREVIOUS);
    if (s_contacts_page == 0U) lv_obj_add_state(previous, LV_STATE_DISABLED);
    lv_obj_t *page_label = make_label(screen, page, 130, 187, 60,
                                      lv_color_hex(0xBFE9F3));
    lv_obj_set_style_text_align(page_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *next = make_button(screen, "下一页", XT_CONTACT_NEXT_XYWH,
                                 ACTION_CONTACTS_NEXT);
    if ((uint8_t)(s_contacts_page + 1U) >= page_count) {
        lv_obj_add_state(next, LV_STATE_DISABLED);
    }
