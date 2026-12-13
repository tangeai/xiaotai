        lv_obj_t *canvas = lv_canvas_create(screen);
        lv_canvas_set_buffer(canvas, s_qr_canvas_buffer, QR_CANVAS_SIZE,
                             QR_CANVAS_SIZE, LV_IMG_CF_TRUE_COLOR);
        lv_canvas_fill_bg(canvas, lv_color_hex(0xFFFFFF), LV_OPA_COVER);
        for (unsigned y = 0; y < 37U; ++y) {
            for (unsigned x = 0; x < 37U; ++x) {
                if ((s_wechat_qr_rows[y] & (1ULL << x)) == 0U) continue;
                for (unsigned dy = 0; dy < 3U; ++dy)
                    for (unsigned dx = 0; dx < 3U; ++dx)
                        lv_canvas_set_px_color(canvas, 12 + x * 3U + dx,
                                              12 + y * 3U + dy,
                                              lv_color_hex(0x000000));
            }
        }
        lv_obj_set_pos(canvas, 92, 38);
#if XIAOTAI_PRODUCT_FONT_SIZE == 24
        lv_img_set_pivot(canvas, 0, 0);
        lv_img_set_zoom(canvas, (uint16_t)(256 * display_driver_height() / 240));
#endif
