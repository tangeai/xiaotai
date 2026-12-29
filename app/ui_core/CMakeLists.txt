# SPDX-License-Identifier: MIT
# Layer-1 pure C11 UI rendering core (xiaotai/ui.h, xiaotai/ui_theme.h,
# xiaotai/key_gesture.h): consumes xiaotai/ui_surface.h, xiaotai/view.h and
# xiaotai/ui_contract.h with zero HAL, video, or vendor SDK dependencies.
set(ui_core_sources
    src/key_gesture.c
    src/ui_core.c
    src/ui_store.c
    src/ui_registry.c
    src/ui_scene.c
    src/ui_input.c
    src/ui_task.c
    src/ui_power.c
    src/ui_frame.c
    src/ui_diag.c
    src/ui_inject.c
    src/ui_commands.c
    src/ui_touch.c
    src/ui_pointer.c
    src/ui_video.c
    src/ui_no_lvgl.c)

set(ui_core_lvgl_sources
        src/lvgl/ui_lvgl.c
        src/lvgl/ui_lvgl_draw.c
        src/lvgl/ui_lvgl_input.c
        src/lvgl/ui_lvgl_port.c)

function(ui_key_policy target directory)
    if(EXISTS "${directory}/xiaotai_product_policy_gen.h")
        configure_file("${directory}/xiaotai_product_policy_gen.h"
            "${CMAKE_CURRENT_BINARY_DIR}/policy/xiaotai_selected_policy.h" COPYONLY)
        target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/policy" "${directory}")
    endif()
endfunction()

if(XIAOTAI_TERMINAL)
    target_compile_definitions(xt_lvgl PUBLIC LV_CONF_PATH="${CMAKE_CURRENT_SOURCE_DIR}/host/lv_conf.h")
    set(terminal_sources ${ui_core_sources} ${ui_core_lvgl_sources})
    list(TRANSFORM terminal_sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    xt_module(xt_ui_core ${terminal_sources})
    ui_key_policy(xt_ui_core "${XT_GENERATED}")
    target_include_directories(xt_ui_core PUBLIC include PRIVATE src)
    target_link_libraries(xt_ui_core PUBLIC xt_ui_base)
    return()
endif()

if(ESP_PLATFORM)
    if(CONFIG_XIAOTAI_UI_LVGL)
        list(APPEND ui_core_sources ${ui_core_lvgl_sources})
    endif()
    list(TRANSFORM ui_core_sources PREPEND "${CMAKE_CURRENT_LIST_DIR}/")
    idf_component_register(SRCS ${ui_core_sources}
                           INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
                           PRIV_INCLUDE_DIRS "${CMAKE_CURRENT_LIST_DIR}/src"
                           REQUIRES xiaotai_port xiaotai_framework xiaotai_eventlog xiaotai_at)
    idf_component_optional_requires(PRIVATE lvgl lvgl__lvgl)
    if(NOT CMAKE_BUILD_EARLY_EXPANSION)
        idf_build_get_property(policy_project PROJECT_DIR)
        ui_key_policy(${COMPONENT_LIB} "${policy_project}/generated")
    endif()
    if(CONFIG_XIAOTAI_UI_LVGL)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE XIAOTAI_UI_HOST_PREVIEW=0)
    endif()
    return()
endif()

# Host build: consume pinned LVGL 9.5.0 via XIAOTAI_HOST_LVGL9 when available.
set(_xt_lvgl9_root "$ENV{XIAOTAI_HOST_LVGL9}")
if(NOT _xt_lvgl9_root AND DEFINED XIAOTAI_HOST_LVGL9)
    set(_xt_lvgl9_root "${XIAOTAI_HOST_LVGL9}")
endif()
set(_xt_have_lvgl9 OFF)
if(_xt_lvgl9_root AND EXISTS "${_xt_lvgl9_root}/lvgl.h")
    set(_xt_have_lvgl9 ON)
    if(NOT TARGET lvgl)
        set(CONFIG_LV_BUILD_DEMOS OFF CACHE BOOL "" FORCE)
        set(CONFIG_LV_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
        set(CONFIG_LV_USE_THORVG_INTERNAL OFF CACHE BOOL "" FORCE)
        set(LV_BUILD_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/host/lv_conf.h"
            CACHE FILEPATH "Configuration for the pinned 3.0 host LVGL 9.5.0" FORCE)
        add_subdirectory("${_xt_lvgl9_root}" "${CMAKE_CURRENT_BINARY_DIR}/lvgl9" EXCLUDE_FROM_ALL)
        target_compile_options(lvgl PRIVATE -Wno-error)
    endif()
    list(APPEND ui_core_sources ${ui_core_lvgl_sources})
endif()

xiaotai_host_require(xiaotai_port xiaotai_framework xiaotai_eventlog xiaotai_at)
add_library(xiaotai_ui_core STATIC ${ui_core_sources})
target_include_directories(xiaotai_ui_core PUBLIC include PRIVATE src)
target_link_libraries(xiaotai_ui_core PUBLIC xiaotai_port xiaotai_framework xiaotai_eventlog xiaotai_at m)
if(_xt_have_lvgl9)
    target_compile_definitions(xiaotai_ui_core PUBLIC CONFIG_XIAOTAI_UI_LVGL=1)
    target_compile_definitions(xiaotai_ui_core PRIVATE XIAOTAI_UI_HOST_PREVIEW=1)
    target_link_libraries(xiaotai_ui_core PUBLIC lvgl::lvgl m)
endif()
if(XIAOTAI_HOST_TESTS AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
