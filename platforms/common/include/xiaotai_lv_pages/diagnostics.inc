#if XIAOTAI_PRODUCT_FONT_SIZE == 16
    const int tabs_y = 40; /* Clear the enlarged back target, including tolerance. */
#else
    const int tabs_y = 36;
#endif
    (void)make_button(screen, "资源", XT_DIAG_TAB_XYWH(0,tabs_y), ACTION_DIAG_SYSTEM);
    (void)make_button(screen, "音频", XT_DIAG_TAB_XYWH(1,tabs_y), ACTION_DIAG_AUDIO);
    (void)make_button(screen, "事件", XT_DIAG_TAB_XYWH(2,tabs_y), ACTION_DIAG_EVENTS);
