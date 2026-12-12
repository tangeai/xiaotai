static void render_header_status(lv_obj_t *screen)
{
    /*
     * HOME_WIFI_REAL_RSSI / HOME_WIFI_SIGNAL_BARS /
     * HOME_WIFI_ICON_ONLY_RIGHT: signal quality without a noisy numeric value.
     */
    s_wifi_signal = lv_obj_create(screen);
    lv_obj_set_pos(s_wifi_signal, 292, 5);
    lv_obj_set_size(s_wifi_signal, 22, 24);
    lv_obj_set_style_bg_opa(s_wifi_signal, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_wifi_signal, 0, 0);
    lv_obj_set_style_pad_all(s_wifi_signal, 0, 0);
    lv_obj_clear_flag(s_wifi_signal,
                      LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
#if CONFIG_TIRTC_NETWORK_4G
    for (uint8_t i = 0; i < 4U; ++i) {
        lv_coord_t height = (lv_coord_t)(4 + i * 3);
        s_wifi_signal_bars[i] = lv_obj_create(s_wifi_signal);
        lv_obj_set_pos(s_wifi_signal_bars[i], (lv_coord_t)(i * 5),
                       (lv_coord_t)(19 - height));
        lv_obj_set_size(s_wifi_signal_bars[i], 3, height);
        set_bg(s_wifi_signal_bars[i], lv_color_hex(0x29424C));
        lv_obj_set_style_radius(s_wifi_signal_bars[i], 1, 0);
        lv_obj_clear_flag(s_wifi_signal_bars[i],
                          LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
#else
    /* Use LVGL's native Wi-Fi glyph so its orientation and proportions are
     * consistent with the rest of the symbol font (the 🛜 visual). */
    lv_obj_t *wifi_glyph = lv_label_create(s_wifi_signal);
    lv_label_set_text(wifi_glyph, LV_SYMBOL_WIFI);
    lv_obj_set_style_text_font(wifi_glyph, product_symbol_font(), 0);
    lv_obj_set_style_text_color(wifi_glyph, lv_color_hex(0x78F0CF), 0);
    lv_obj_align(wifi_glyph, LV_ALIGN_CENTER, 0, 0);
    lv_obj_clear_flag(wifi_glyph, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    s_wifi_signal_bars[0] = wifi_glyph;
    for (uint8_t i = 1; i < 4U; ++i) {
        s_wifi_signal_bars[i] = NULL;
    }
#endif

    s_clock = make_label(screen, "--:--", 224, 8, 58,
                         lv_color_hex(0x91B0BC));
    lv_obj_set_style_text_align(s_clock, LV_TEXT_ALIGN_RIGHT, 0);
}

static void render_header(lv_obj_t *screen, const char *title)
{
    lv_coord_t title_x = s_header_has_back ? 50 : 14;
    lv_coord_t title_width = s_header_has_back ? 154 : 190;
    if (strcmp(title, "小钛") == 0) {
        /* HOME_BRAND_ROBOT_MARK: code-native product mark, no bitmap asset. */
        lv_obj_t *mark = lv_obj_create(screen);
        lv_obj_set_pos(mark, 14, 7);
        lv_obj_set_size(mark, 20, 20);
        set_bg(mark, lv_color_hex(0x72DEF8));
        lv_obj_set_style_radius(mark, 6, 0);
        lv_obj_set_style_pad_all(mark, 0, 0);
        lv_obj_clear_flag(mark, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        for (uint8_t i = 0; i < 2U; ++i) {
            lv_obj_t *eye = lv_obj_create(mark);
            lv_obj_set_pos(eye, (lv_coord_t)(4 + i * 9), 7);
            lv_obj_set_size(eye, 3, 5);
            set_bg(eye, lv_color_hex(0x07151C));
            lv_obj_set_style_radius(eye, LV_RADIUS_CIRCLE, 0);
            lv_obj_clear_flag(eye, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        }
        title_x = 40;
        title_width = 164;
    }
    s_header_title = make_label(screen, title, title_x, 8, title_width,
                                lv_color_hex(0xBFE9F3));
    lv_label_set_long_mode(s_header_title, LV_LABEL_LONG_DOT);
    lv_obj_set_height(s_header_title, 22);

    render_header_status(screen);
}
