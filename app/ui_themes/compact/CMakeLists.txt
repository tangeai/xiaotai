# SPDX-License-Identifier: MIT
# Layer-1 pure C11 compact square/round/portrait colour theme (xiaotai/theme_compact.h).
set(compact_sources
    src/compact_theme.c
    src/compact_kit.c
    src/compact_pages.c
    src/compact_form.c)

if(ESP_PLATFORM)
    list(TRANSFORM compact_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${compact_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src"
                           REQUIRES xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit
                           PRIV_REQUIRES lvgl)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit)
add_library(xiaotai_theme_compact STATIC)
target_include_directories(xiaotai_theme_compact PUBLIC include PRIVATE src)
target_link_libraries(xiaotai_theme_compact PUBLIC xiaotai_port xiaotai_framework xiaotai_ui_core xiaotai_theme_lcd_kit)
if(TARGET lvgl::lvgl)
    target_sources(xiaotai_theme_compact PRIVATE ${compact_sources})
    target_link_libraries(xiaotai_theme_compact PRIVATE lvgl::lvgl m)
else()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/compact_stub.c" "typedef int xiaotai_compact_no_lvgl_t;\n")
    target_sources(xiaotai_theme_compact PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/compact_stub.c")
endif()
