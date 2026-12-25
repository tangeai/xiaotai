# SPDX-License-Identifier: MIT
if(TARGET lvgl::lvgl)
    xiaotai_host_test(ui_theme_lcd_fonts SOURCES lcd_fonts_test.c LINK xiaotai_theme_lcd_kit lvgl::lvgl)
endif()
