# SPDX-License-Identifier: MIT
if(TARGET lvgl::lvgl)
    if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        xiaotai_host_test(ui_theme_lifecycle
            SOURCES theme_lifecycle_test.c
            LINK xiaotai_theme_lcd320 xiaotai_theme_compact lvgl::lvgl)
        if(APPLE)
            # The Darwin --wrap adapter runs at the C link step.
            set_property(TARGET ui_theme_lifecycle PROPERTY LINKER_LANGUAGE C)
        endif()
        foreach(fn xiaotai_theme_lcd_farewell xiaotai_theme_lcd_sleep_sooner lv_image_cache_drop)
            target_link_options(ui_theme_lifecycle PRIVATE "LINKER:--wrap=${fn}")
        endforeach()
    endif()
    xiaotai_host_test(lcd_face_live
        SOURCES lcd_face_live_test.c ../lcd_kit/src/lcd_face_live.c
        INCLUDE ../lcd_kit/src LINK xiaotai_theme_lcd_kit)
    target_compile_definitions(lcd_face_live PRIVATE
        xiaotai_ui_host_painter_ex=fixture_painter
        xiaotai_ui_host_paint=fixture_paint
        xiaotai_time_us=fixture_time_us)
    xiaotai_host_test(lcd480_contract
        SOURCES lcd480_contract_test.c
        LINK xiaotai_theme_lcd480)
    xiaotai_host_test(ui_themes_rgb888
        SOURCES ui_themes_rgb888_test.c
        LINK xiaotai_ui_core xiaotai_theme_lcd_kit xiaotai_theme_lcd320
             xiaotai_theme_lcd480 xiaotai_theme_compact
             lvgl::lvgl m
        TIMEOUT 120)
endif()
