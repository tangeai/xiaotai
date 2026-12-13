static lv_obj_t *make_home_menu_button(lv_obj_t *parent)
{
    /* HOME_MENU_FLOATING_DOTS: enlarged S3 target with quiet visual chrome. */
    lv_obj_t *button = lv_btn_create(parent);
#if XIAOTAI_PRODUCT_FONT_SIZE == 16
    lv_obj_set_pos(button, 264, 186);
    lv_obj_set_size(button, 48, 48);
#else
    lv_obj_set_pos(button, 268, 188);
    lv_obj_set_size(button, 40, 40);
#endif
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17313D), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_40, LV_STATE_PRESSED);
    XT_CLICK(button, on_action, (void *)(uintptr_t)ACTION_MENU);
    for (uint8_t i = 0; i < 3U; ++i) {
        lv_obj_t *dot = lv_obj_create(button);
#if XIAOTAI_PRODUCT_FONT_SIZE == 16
        lv_obj_set_pos(dot, (lv_coord_t)(11 + i * 10), 21);
#else
        lv_obj_set_pos(dot, (lv_coord_t)(7 + i * 10), 17);
#endif
        lv_obj_set_size(dot, 5, 5);
        set_bg(dot, lv_color_hex(0x72DEF8));
        lv_obj_set_style_bg_opa(dot, LV_OPA_80, 0);
        lv_obj_set_style_radius(dot, LV_RADIUS_CIRCLE, 0);
        lv_obj_clear_flag(dot, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    return button;
}

/* Shared alpha4 artwork; native-size variants require no runtime scaling. */
static const lv_img_dsc_t s_wechat_call_icon = {
    .header.always_zero = 0,
    .header.w = XIAOTAI_WECHAT_CALL_SMALL_WIDTH,
    .header.h = XIAOTAI_WECHAT_CALL_SMALL_HEIGHT,
    .data_size = sizeof(xiaotai_wechat_call_small),
    .header.cf = LV_IMG_CF_ALPHA_4BIT,
    .data = xiaotai_wechat_call_small,
};

#if XIAOTAI_PRODUCT_FONT_SIZE == 24
static const lv_img_dsc_t s_wechat_call_icon_big = {
    .header.always_zero = 0,
    .header.w = XIAOTAI_WECHAT_CALL_BIG_WIDTH,
    .header.h = XIAOTAI_WECHAT_CALL_BIG_HEIGHT,
    .data_size = sizeof(xiaotai_wechat_call_big),
    .header.cf = LV_IMG_CF_ALPHA_4BIT,
    .data = xiaotai_wechat_call_big,
};
#endif

static lv_obj_t *make_home_wechat_button(lv_obj_t *parent)
{
    /* HOME_WECHAT_CALL_ICON / HOME_WECHAT_COMPOSITE_BITMAP: a single image
     * communicates WeChat calling without clipped text or layered glyphs. */
    lv_obj_t *button = lv_btn_create(parent);
#if XIAOTAI_PRODUCT_FONT_SIZE == 16
    lv_obj_set_pos(button, 264, 134);
    lv_obj_set_size(button, 48, 48);
#else
    lv_obj_set_pos(button, 268, 137);
    lv_obj_set_size(button, 40, 40);
#endif
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, lv_color_hex(XIAOTAI_WECHAT_CALL_BORDER), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(XIAOTAI_WECHAT_CALL_BACKGROUND), 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(XIAOTAI_WECHAT_CALL_PRESSED), LV_STATE_PRESSED);
    XT_CLICK(button, on_action, (void *)(uintptr_t)ACTION_WECHAT_QUICK);
    lv_obj_t *icon = lv_img_create(button);
#if XIAOTAI_PRODUCT_FONT_SIZE == 24
    if (xiaotai_wechat_call_use_big(display_driver_height())) {
        lv_img_set_src(icon, &s_wechat_call_icon_big);
    } else
#endif
    {
        lv_img_set_src(icon, &s_wechat_call_icon);
    }
    lv_obj_set_style_img_recolor(icon, lv_color_hex(XIAOTAI_WECHAT_CALL_FOREGROUND), 0);
    lv_obj_set_style_img_recolor_opa(icon, LV_OPA_COVER, 0);
    lv_obj_center(icon);
    lv_obj_clear_flag(icon, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return button;
}

static lv_obj_t *make_header_back_button(lv_obj_t *parent,
                                         product_action_t action)
{
    /* HEADER_BACK_NATIVE_CHEVRON: built-in LVGL symbol, never a CJK tofu box. */
    s_header_has_back = true;
    lv_obj_t *button = lv_btn_create(parent);
#if XIAOTAI_PRODUCT_FONT_SIZE == 16
    lv_obj_set_pos(button, 2, 0);
    lv_obj_set_size(button, 48, 36);
    lv_obj_set_ext_click_area(button, 2);
#else
    lv_obj_set_pos(button, 4, 2);
    lv_obj_set_size(button, 40, 34);
#endif
    lv_obj_set_style_radius(button, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_border_width(button, 0, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_opa(button, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x17313D), LV_STATE_PRESSED);
    lv_obj_set_style_bg_opa(button, LV_OPA_40, LV_STATE_PRESSED);
    XT_CLICK(button, on_action, (void *)(uintptr_t)action);
    lv_obj_t *chevron = lv_label_create(button);
    lv_label_set_text(chevron, LV_SYMBOL_LEFT);
    lv_obj_set_style_text_font(chevron, product_symbol_font(), 0);
    lv_obj_set_style_text_color(chevron, lv_color_hex(0x72DEF8), 0);
    lv_obj_center(chevron);
    return button;
}
