# SPDX-License-Identifier: MIT
if(TARGET lvgl::lvgl)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        xiaotai_host_test(lcd_face_heap SOURCES lcd_face_heap_test.c INCLUDE ../src LINK xiaotai_theme_lcd_kit)
        target_link_options(lcd_face_heap PRIVATE
            -Wl,--wrap=xiaotai_mem_alloc,--wrap=xiaotai_mem_calloc,--wrap=xiaotai_mem_free)
    endif()
    if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        xiaotai_host_test(lcd_code_oom SOURCES code_oom_test.c INCLUDE ../src LINK xiaotai_theme_lcd_kit)
        set_property(TARGET lcd_code_oom PROPERTY LINKER_LANGUAGE C)
        target_link_options(lcd_code_oom PRIVATE LINKER:--wrap=lv_obj_create LINKER:--wrap=lv_label_create
            LINKER:--wrap=lv_image_create LINKER:--wrap=lv_qrcode_create LINKER:--wrap=xiaotai_ui_template_find)
    endif()
    xiaotai_host_test(lcd480_square SOURCES lcd_square_test.c INCLUDE ../src LINK xiaotai_theme_lcd_kit)
    xiaotai_host_test(ui_theme_lcd_fonts SOURCES lcd_fonts_test.c LINK xiaotai_theme_lcd_kit lvgl::lvgl)
endif()
