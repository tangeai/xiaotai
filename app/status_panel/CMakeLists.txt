# SPDX-License-Identifier: MIT
# Monochrome status fallback and live display binding. Standalone home
# pages use touch_ui with optional CJK glyphs.
if(ESP_PLATFORM)
    idf_build_get_property(project_dir PROJECT_DIR)
    include("${project_dir}/generated/xiaotai_3_0.cmake")
endif()

# An omitted manifest keeps direct host builds fully enabled. Preserve explicit OFF/0.
set(ui_feature_names CALL WECHAT AI_TALK ROOM LIVE_VIEW VIDEO_CALL)
set(ui_features "")
foreach(feature IN LISTS ui_feature_names)
    if(NOT DEFINED XIAOTAI_FEATURE_${feature})
        set(XIAOTAI_FEATURE_${feature} 1)
    endif()
    list(APPEND ui_features "XIAOTAI_FEATURE_${feature}=$<BOOL:${XIAOTAI_FEATURE_${feature}}>")
endforeach()

# Disable the optional 16x16 glyphs on products short of flash.
if(NOT DEFINED XIAOTAI_STATUS_PANEL_CJK)
    set(XIAOTAI_STATUS_PANEL_CJK ON)
endif()
set(panel_screen_sources src/live_screen.c src/live_screen_render.c src/live_screen_app.c)
set(panel_live_sources ${panel_screen_sources} src/status_panel_font.c)
set(panel_sources src/status_panel.c src/touch_ui.c src/status_panel_cjk.c ${panel_live_sources})
if(XIAOTAI_STATUS_PANEL_CJK)
    list(APPEND panel_sources src/status_panel_cjk16.c)
    set(panel_cjk 1)
else()
    set(panel_cjk 0)
endif()
if(ESP_PLATFORM)
    list(TRANSFORM panel_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    set(panel_includes "${CMAKE_CURRENT_LIST_DIR}/include")
    set(panel_requires xiaotai_desk xiaotai_framework xiaotai_port)
    # The final component list is available only after IDF expands requirements.
    if(NOT "xiaotai_ui_core" IN_LIST BUILD_COMPONENTS AND NOT "xiaotai_ui_core" IN_LIST COMPONENTS)
        list(APPEND panel_sources "${CMAKE_CURRENT_LIST_DIR}/../ui_core/src/key_gesture.c")
        list(APPEND panel_includes "${CMAKE_CURRENT_LIST_DIR}/../ui_core/include")
    endif()
    idf_component_register(SRCS ${panel_sources}
                           INCLUDE_DIRS ${panel_includes}
                           REQUIRES ${panel_requires})
    idf_component_optional_requires(PRIVATE xiaotai_ui_core)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        set(branding_header "${project_dir}/generated/xiaotai_product_policy_gen.h")
        if(EXISTS "${branding_header}")
            target_compile_definitions(${COMPONENT_LIB} PRIVATE
                XIAOTAI_BRANDING_POLICY_HEADER="${branding_header}")
        endif()
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${ui_features} XIAOTAI_STATUS_PANEL_CJK=${panel_cjk})
    return()
endif()

# Compiled without a header of the business: xiaotai_desk only defines what
# xiaotai/desk_ui_contract.h and xiaotai/ui_contract.h declare, at link time.
xiaotai_host_require(xiaotai_framework xiaotai_port xiaotai_desk xiaotai_ui_core)
add_library(xiaotai_status_panel STATIC ${panel_sources})
target_include_directories(xiaotai_status_panel PUBLIC include)
target_link_libraries(xiaotai_status_panel PUBLIC xiaotai_framework xiaotai_port xiaotai_ui_core INTERFACE $<LINK_ONLY:xiaotai_desk>)
target_compile_definitions(xiaotai_status_panel PRIVATE ${ui_features} XIAOTAI_STATUS_PANEL_CJK=${panel_cjk})
if(XIAOTAI_HOST_TESTS)
    add_subdirectory(tests)
endif()
