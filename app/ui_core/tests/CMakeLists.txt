# SPDX-License-Identifier: MIT
xiaotai_host_test(ui_key_policy SOURCES key_policy_test.c ../src/key_gesture.c
    INCLUDE policy ../include INCLUDE_ONLY xiaotai_framework xiaotai_port)
xiaotai_host_test(ui_core SOURCES ui_core_test.c LINK xiaotai_ui_core)
target_link_options(ui_core PRIVATE LINKER:--wrap=xiaotai_task_create)
if(APPLE)
    # The host link wrapper handles C executables, even when LVGL brings in C++.
    set_target_properties(ui_core PROPERTIES LINKER_LANGUAGE C)
endif()
xiaotai_host_test(ui_pixels SOURCES ui_pixels_test.c LINK xiaotai_ui_core)
target_include_directories(ui_pixels PRIVATE "../src")

if(_xt_have_lvgl9)
    xiaotai_host_test(lcd480_strips SOURCES lcd480_strips_test.c INCLUDE ../src LINK xiaotai_ui_core)
    xiaotai_host_test(lcd480_strips_async SOURCES lcd480_strips_test.c ../src/lvgl/ui_lvgl_port.c
                      INCLUDE ../src LINK xiaotai_ui_core pthread)
    target_compile_definitions(lcd480_strips_async PRIVATE CONFIG_XIAOTAI_UI_PRESENT_TASK=1 TEST_FLUSH_AFFINITY=1)
    target_link_options(lcd480_strips_async PRIVATE LINKER:--wrap=xiaotai_task_create)
    if(APPLE)
        # Use the host's Darwin wrapper even when LVGL brings in C++.
        set_target_properties(lcd480_strips_async PROPERTIES LINKER_LANGUAGE C)
    endif()
    xiaotai_host_test(lcd480_replay SOURCES lcd480_replay_test.c
                      INCLUDE ../src LINK xiaotai_theme_lcd480)
    xiaotai_host_test(ui_lvgl_step SOURCES ui_lvgl_step_test.c ../src/lvgl/ui_lvgl.c LINK xiaotai_ui_core)
    target_compile_definitions(ui_lvgl_step PRIVATE
                               CONFIG_XIAOTAI_UI_DRAW_GUARD=1 XIAOTAI_UI_HOST_PREVIEW=1)
    target_include_directories(ui_lvgl_step PRIVATE "../src")
    target_link_options(ui_lvgl_step PRIVATE LINKER:--wrap=lv_image_cache_drop)
    xiaotai_host_test(ui_video_fence SOURCES video_fence_test.c ../src/lvgl/ui_lvgl_port.c
                      INCLUDE ../src LINK xiaotai_ui_core pthread)
    target_compile_definitions(ui_video_fence PRIVATE CONFIG_XIAOTAI_UI_PRESENT_TASK=1)
    if(XIAOTAI_HOST_SANITIZE)
        add_test(NAME ui_video_clear_fence COMMAND ui_video_fence clear)
        set_tests_properties(ui_video_clear_fence PROPERTIES LABELS ui_core TIMEOUT 15)
    endif()
    xiaotai_host_test(ui_lvgl_step_async_present
                      SOURCES ui_lvgl_step_test.c ../src/lvgl/ui_lvgl_port.c
                      LINK xiaotai_ui_core pthread)
    target_include_directories(ui_lvgl_step_async_present PRIVATE "../src")
    target_compile_definitions(ui_lvgl_step_async_present PRIVATE
                               CONFIG_XIAOTAI_UI_PRESENT_TASK=1 XIAOTAI_UI_HOST_PREVIEW=1)
    foreach(target ui_lvgl_step ui_lvgl_step_async_present)
        target_link_options(${target} PRIVATE LINKER:--wrap=xiaotai_mem_has_external
                            LINKER:--wrap=xiaotai_mem_stats LINKER:--wrap=ui_alloc_aligned)
        if(APPLE)
            set_target_properties(${target} PROPERTIES LINKER_LANGUAGE C)
        endif()
    endforeach()
endif()

if(XIAOTAI_HOST_SANITIZE)
    set(external_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${CMAKE_CURRENT_SOURCE_DIR}/../include"
        "-I${XIAOTAI_ROOT}/common/framework/include"
        "-I${XIAOTAI_ROOT}/port/include"
        "-I${XIAOTAI_ROOT}/port/host/include")
    add_test(NAME app_ui_core_external_contract_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 ${external_contract_flags}
                     "${CMAKE_CURRENT_SOURCE_DIR}/external_contract.c")
    add_test(NAME app_ui_core_external_contract_cpp17
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 ${external_contract_flags}
                     "${CMAKE_CURRENT_SOURCE_DIR}/external_contract.cpp")
    set_tests_properties(app_ui_core_external_contract_c11 app_ui_core_external_contract_cpp17
                         PROPERTIES LABELS ui_core)

    add_test(NAME app_ui_core_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
             "-I${XIAOTAI_ROOT}/common/framework/include"
             "-I${XIAOTAI_ROOT}/common/eventlog/include"
             "-I${XIAOTAI_ROOT}/common/at/include"
             "-I${XIAOTAI_ROOT}/port/include"
             "-I${XIAOTAI_ROOT}/port/host/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../src"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/key_gesture.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_core.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_store.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_registry.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_scene.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_input.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_task.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_power.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_frame.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_diag.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_inject.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_commands.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_touch.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_pointer.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_video.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_no_lvgl.c")
    set_tests_properties(app_ui_core_headers_c11 PROPERTIES LABELS ui_core)
endif()

if(UNIX AND NOT CMAKE_CROSSCOMPILING)
    xiaotai_host_test(ui_external SOURCES ui_external_test.c INCLUDE ../src LINK xiaotai_ui_core pthread)
    if(_xt_have_lvgl9)
        target_link_options(ui_external PRIVATE
                            LINKER:--wrap=xiaotai_task_borrow_current
                            LINKER:--wrap=xiaotai_timer_start)
        if(APPLE)
            set_target_properties(ui_external PROPERTIES LINKER_LANGUAGE C)
        endif()
    endif()
endif()

if(_xt_have_lvgl9)
    xiaotai_host_test(ui_video_direct SOURCES ui_video_direct_test.c INCLUDE ../src LINK xiaotai_ui_core)
    xiaotai_host_test(ui_video_direct_async SOURCES ui_video_direct_test.c ../src/lvgl/ui_lvgl_port.c
                      INCLUDE ../src LINK xiaotai_ui_core pthread)
    target_compile_definitions(ui_video_direct_async PRIVATE CONFIG_XIAOTAI_UI_PRESENT_TASK=1)
endif()
