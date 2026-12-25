# SPDX-License-Identifier: MIT
# Status panel (include/xiaotai/status_panel.h): the desk's live status as
# text bands on an RGB565 screen, plain C with its own bitmap font; the touch
# UI (include/xiaotai/touch_ui.h): pages, buttons, tabs and an overlay with
# the same font and 16x16 Chinese glyphs for finger use. A product short of
# flash sets XIAOTAI_STATUS_PANEL_CJK OFF (about 230 KB of glyphs left out;
# Chinese text is then drawn as '?').
if(NOT DEFINED XIAOTAI_STATUS_PANEL_CJK)
    set(XIAOTAI_STATUS_PANEL_CJK ON)
endif()
set(panel_sources src/status_panel.c src/status_panel_font.c src/touch_ui.c src/status_panel_cjk.c src/key_gesture.c src/live_screen.c)
if(XIAOTAI_STATUS_PANEL_CJK)
    list(APPEND panel_sources src/status_panel_cjk16.c)
    set(panel_cjk 1)
else()
    set(panel_cjk 0)
endif()
if(ESP_PLATFORM)
    list(TRANSFORM panel_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${panel_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           REQUIRES xiaotai_desk xiaotai_framework xiaotai_port)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_STATUS_PANEL_CJK=${panel_cjk})
    return()
endif()

# Compiled without a header of the business: xiaotai_desk only defines what
# xiaotai/desk_ui_contract.h and xiaotai/ui_contract.h declare, at link time.
xiaotai_host_require(xiaotai_framework xiaotai_port xiaotai_desk)
add_library(xiaotai_status_panel STATIC ${panel_sources})
target_include_directories(xiaotai_status_panel PUBLIC include)
target_link_libraries(xiaotai_status_panel PUBLIC xiaotai_framework xiaotai_port INTERFACE $<LINK_ONLY:xiaotai_desk>)
target_compile_definitions(xiaotai_status_panel PRIVATE XIAOTAI_STATUS_PANEL_CJK=${panel_cjk})
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
