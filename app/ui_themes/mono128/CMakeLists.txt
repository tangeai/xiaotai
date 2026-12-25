# SPDX-License-Identifier: MIT
# Layer-1 pure C11 128x64 1-bit monochrome FRAME theme (xiaotai/theme_mono128.h).
set(mono128_sources
    src/mono_canvas.c
    src/mono_glyph5.c
    src/mono_pages.c
    src/mono_theme.c)

if(ESP_PLATFORM)
    list(TRANSFORM mono128_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${mono128_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src"
                           REQUIRES xiaotai_port xiaotai_framework xiaotai_ui_core)
    return()
endif()

xiaotai_host_require(xiaotai_port xiaotai_framework xiaotai_ui_core)
add_library(xiaotai_theme_mono128 STATIC ${mono128_sources})
target_include_directories(xiaotai_theme_mono128 PUBLIC include PRIVATE src)
target_link_libraries(xiaotai_theme_mono128 PUBLIC xiaotai_port xiaotai_framework xiaotai_ui_core)
if(XIAOTAI_HOST_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
