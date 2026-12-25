# SPDX-License-Identifier: MIT
# Layer-1 pure C11 large colour theme (800x480+, 26 px text, xiaotai/theme_lcd480.h).
set(lcd480_sources src/theme_lcd480.c src/lcd480_background.c)

if(ESP_PLATFORM)
    list(TRANSFORM lcd480_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${lcd480_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src"
                           REQUIRES xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit
                           PRIV_REQUIRES lvgl)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit)
add_library(xiaotai_theme_lcd480 STATIC)
target_include_directories(xiaotai_theme_lcd480 PUBLIC include PRIVATE src)
target_link_libraries(xiaotai_theme_lcd480 PUBLIC xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit)
if(TARGET lvgl::lvgl)
    target_sources(xiaotai_theme_lcd480 PRIVATE ${lcd480_sources})
    target_link_libraries(xiaotai_theme_lcd480 PRIVATE lvgl::lvgl)
else()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/lcd480_stub.c" "typedef int xiaotai_lcd480_no_lvgl_t;\n")
    target_sources(xiaotai_theme_lcd480 PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/lcd480_stub.c")
endif()
