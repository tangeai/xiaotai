    if (!available) {
        (void)make_label(screen, "联系人已更新，请返回重试", 48, 88, 224,
                         lv_color_hex(0xABC0C9));
        return;
    }
    lv_obj_t *name = make_label(screen, contact->name, XT_CONTACT_NAME_XYW,
                                lv_color_hex(0xFFFFFF));
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    const char *source = contact->source == STARTER_CONTACT_WECHAT
                             ? "来源：微信" : "来源：智能设备";
    lv_obj_t *source_label = make_label(screen, source, XT_CONTACT_SOURCE_XYW,
                                        lv_color_hex(0x72DEF8));
    lv_obj_set_style_text_align(source_label, LV_TEXT_ALIGN_CENTER, 0);
#if XIAOTAI_PRODUCT_FONT_SIZE != 24
    if (!s_contact_video_visible) {
        (void)make_button(screen, "语音通话", XT_VOICE_ONLY_XYWH, ACTION_VOICE_CALL);
        return;
    }
#endif
    (void)make_button(screen, "语音通话", XT_VOICE_XYWH, ACTION_VOICE_CALL);
    (void)make_button(screen, "视频通话", XT_VIDEO_XYWH, ACTION_VIDEO_CALL);
