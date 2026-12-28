# SPDX-License-Identifier: MIT
if(TARGET lvgl::lvgl)
    xiaotai_host_test(lcd480_contract
        SOURCES lcd480_contract_test.c
        LINK xiaotai_theme_lcd480)
    xiaotai_host_test(ui_themes_rgb888
        SOURCES ui_themes_rgb888_test.c
        LINK xiaotai_ui_core xiaotai_theme_lcd_kit xiaotai_theme_lcd320
             xiaotai_theme_lcd480 xiaotai_theme_compact xiaotai_theme_mono128
             lvgl::lvgl m
        TIMEOUT 120)
endif()
