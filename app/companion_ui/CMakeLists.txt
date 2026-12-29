# SPDX-License-Identifier: MIT
# Layer-1 pure C11 stateless companion UI projector (app/companion_ui):
# consumes only frozen ui_contract.h, view.h, framework.h, live_types.h,
# app/ui_core (ui.h, key_gesture.h), and falls back cleanly to app/status_panel
# when full_ui_capable is false. Zero L2/L4/L5/L6/L7 private includes and zero
# raw heap allocations.
set(companion_ui_sources
    src/companion_actions.c
    src/companion_contacts.c
    src/companion_ui.c
    src/companion_live.c
    src/companion_video.c
    src/companion_pages_home.c
    src/companion_pages_comms.c
    src/companion_pages_sys.c)

if(ESP_PLATFORM)
    # IDF can evaluate components outside the top-level variable scope.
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

foreach(feature ROOM LIVE_VIEW)
    if(NOT ESP_PLATFORM OR XIAOTAI_FEATURE_${feature})
        string(TOLOWER "${feature}" page)
        list(APPEND companion_ui_sources "src/companion_pages_${page}.c")
    endif()
endforeach()

if(XIAOTAI_TERMINAL)
    set(terminal_sources ${companion_ui_sources} src/render_context.c
        terminal/entry.c terminal/projector.c terminal/panel_state.c
        terminal/snapshot.c terminal/panel_local.c terminal/console.c)
    list(TRANSFORM terminal_sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    xt_module(xt_companion ${terminal_sources})
    target_include_directories(xt_companion PRIVATE include src)
    set(branding_header "${XT_GENERATED}/xiaotai_product_policy_gen.h")
    if(XT_GENERATED AND EXISTS "${branding_header}")
        target_compile_definitions(xt_companion PRIVATE
            XIAOTAI_BRANDING_POLICY_HEADER="${branding_header}")
    endif()
    target_compile_definitions(xt_companion PRIVATE ${ui_features} XT_TERMINAL_NEEDS=${XIAOTAI_PRODUCT_NEEDS_MASK})
    target_link_libraries(xt_companion PRIVATE xt_ui_core)
    target_compile_definitions(xt_panel_replay PRIVATE ${ui_features})
    target_include_directories(xt_panel_replay PRIVATE src)
    target_sources(xt_panel_replay PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests/square_contact_fixture.c")
    if(TARGET "${XT_LINUX_PROGRAM}")
        # Only main and foreground share the launcher's hook record.
        target_sources(${XT_LINUX_PROGRAM} PRIVATE terminal/foreground.c)
        target_include_directories(${XT_LINUX_PROGRAM} PRIVATE terminal/launcher)
    endif()
    return()
endif()

if(ESP_PLATFORM)
    list(APPEND companion_ui_sources src/companion_start.c)
    list(TRANSFORM companion_ui_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    # The two landscape themes are separate components. Keep the other
    # renderers private to the LVGL provider.
    set(compact_dir "${CMAKE_CURRENT_LIST_DIR}/../ui_themes/compact")
    set(eyes_dir "${CMAKE_CURRENT_LIST_DIR}/../ui_themes/dual_eye")
    if(CONFIG_XIAOTAI_UI_LVGL)
        include("${compact_dir}/sources.cmake")
        list(APPEND companion_ui_sources "${eyes_dir}/dual_eye.c")
    endif()
    idf_component_register(SRCS ${companion_ui_sources} ${compact_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src" "${compact_dir}/include"
                           REQUIRES xiaotai_framework xiaotai_port xiaotai_ui_core xiaotai_status_panel
                           PRIV_REQUIRES xiaotai_theme_lcd320 xiaotai_theme_lcd480 xiaotai_theme_lcd_kit lvgl)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        set(branding_header "${project_dir}/generated/xiaotai_product_policy_gen.h")
        if(EXISTS "${branding_header}")
            target_compile_definitions(${COMPONENT_LIB} PRIVATE
                XIAOTAI_BRANDING_POLICY_HEADER="${branding_header}")
        endif()
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE ${ui_features})
    # Preserve the generated component metadata consumed by config checks.
    foreach(feature ROOM LIVE_VIEW WECHAT VIDEO_CALL)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE
            "COMP_HAS_${feature}=$<BOOL:${XIAOTAI_FEATURE_${feature}}>")
    endforeach()
    return()
endif()

xiaotai_host_require(xiaotai_framework xiaotai_port xiaotai_ui_core xiaotai_status_panel)
add_library(xiaotai_companion_ui STATIC ${companion_ui_sources})
target_compile_definitions(xiaotai_companion_ui PRIVATE ${ui_features})
target_include_directories(xiaotai_companion_ui PUBLIC include PRIVATE src)
target_link_libraries(xiaotai_companion_ui
    PUBLIC xiaotai_framework xiaotai_port xiaotai_ui_core xiaotai_status_panel
    INTERFACE $<LINK_ONLY:xiaotai_desk>)
if(TARGET lvgl::lvgl)
    # Host provider replays compile companion_start.c in the executable.
    xiaotai_host_require(xiaotai_theme_compact)
    add_subdirectory(../ui_themes/dual_eye "${CMAKE_BINARY_DIR}/components/app/ui_themes/dual_eye")
    target_link_libraries(xiaotai_companion_ui INTERFACE xiaotai_theme_compact xiaotai_theme_dual_eye)
endif()
if(XIAOTAI_HOST_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
