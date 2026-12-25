# SPDX-License-Identifier: MIT
# Layer-1 pure C11 320x240 landscape colour theme (xiaotai/theme_lcd320.h).
set(lcd320_sources src/theme_lcd320.c)

if(ESP_PLATFORM)
    list(TRANSFORM lcd320_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${lcd320_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit
                           PRIV_REQUIRES lvgl)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit)
add_library(xiaotai_theme_lcd320 STATIC)
target_include_directories(xiaotai_theme_lcd320 PUBLIC include)
target_link_libraries(xiaotai_theme_lcd320 PUBLIC xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit)
if(TARGET lvgl::lvgl)
    target_sources(xiaotai_theme_lcd320 PRIVATE ${lcd320_sources})
    target_link_libraries(xiaotai_theme_lcd320 PRIVATE lvgl::lvgl)
else()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/lcd320_stub.c" "typedef int xiaotai_lcd320_no_lvgl_t;\n")
    target_sources(xiaotai_theme_lcd320 PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/lcd320_stub.c")
endif()
