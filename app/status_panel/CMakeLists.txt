# SPDX-License-Identifier: MIT
# Status panel (include/xiaotai/status_panel.h): the desk's live status as
# text bands on an RGB565 screen, plain C with its own bitmap font; the touch
# UI (include/xiaotai/touch_ui.h): pages, buttons, tabs and an overlay with
# the same font for finger use.
set(panel_sources src/status_panel.c src/status_panel_font.c src/touch_ui.c)
if(ESP_PLATFORM)
    list(TRANSFORM panel_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${panel_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_desk xiaotai_port)
    return()
endif()

xiaotai_host_require(xiaotai_desk)
add_library(xiaotai_status_panel STATIC ${panel_sources})
target_include_directories(xiaotai_status_panel PUBLIC include)
target_link_libraries(xiaotai_status_panel PUBLIC xiaotai_desk)
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
