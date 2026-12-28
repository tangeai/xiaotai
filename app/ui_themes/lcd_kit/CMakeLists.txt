# SPDX-License-Identifier: MIT
# Layer-1 pure C11 colour theme kit (xiaotai/theme_lcd.h) for LVGL 9.5.0.
set(lcd_kit_core
    src/lcd_kit_unit.c
    src/lcd_actor.c)
set(lcd_kit_views
    src/lcd_kit.c
    src/lcd_layout.c
    src/lcd_widgets.c
    src/lcd_motion.c
    src/lcd_home.c
    src/lcd_clock.c
    src/lcd_caption.c
    src/lcd_face.c
    src/lcd_face_ink.c
    src/lcd_face_look.c
    src/lcd_face_data.c
    src/lcd_face_life.c
    src/lcd_face_live.c
    src/lcd_face_simple.c
    src/lcd_pages.c
    src/lcd_form.c
    src/lcd_font_scaled.c
    assets/lcd_icons.c
    assets/lcd_font_num.c
    assets/lcd_phone_key.c
    assets/ui_font_cn_18.c
    assets/ui_font_cn_18_supplement.c
    assets/lcd_font_cn_26.c)

if(XIAOTAI_TERMINAL)
    set(terminal_sources ${lcd_kit_core} ${lcd_kit_views})
    list(TRANSFORM terminal_sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    xt_module(xt_lcd_kit ${terminal_sources})
    target_include_directories(xt_lcd_kit PUBLIC include PRIVATE src assets)
    target_link_libraries(xt_lcd_kit PUBLIC xt_ui_core)
    set_target_properties(xt_lcd_kit PROPERTIES JOB_POOL_COMPILE large_source)
    return()
endif()

if(ESP_PLATFORM)
    set(idf_srcs ${lcd_kit_core} ${lcd_kit_views})
    list(TRANSFORM idf_srcs PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${idf_srcs}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src" "${CMAKE_CURRENT_LIST_DIR}/assets"
                           REQUIRES xiaotai_port xiaotai_framework xiaotai_ui_core
                           PRIV_REQUIRES lvgl)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_framework xiaotai_ui_core)
add_library(xiaotai_theme_lcd_kit STATIC ${lcd_kit_core})
target_include_directories(xiaotai_theme_lcd_kit PUBLIC include PRIVATE src assets)
target_link_libraries(xiaotai_theme_lcd_kit PUBLIC xiaotai_port xiaotai_framework xiaotai_ui_core)
if(TARGET lvgl::lvgl)
    target_sources(xiaotai_theme_lcd_kit PRIVATE ${lcd_kit_views})
    target_link_libraries(xiaotai_theme_lcd_kit PUBLIC lvgl::lvgl m)
endif()
if(XIAOTAI_HOST_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
