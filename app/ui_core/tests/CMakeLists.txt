# SPDX-License-Identifier: MIT
xiaotai_host_test(ui_core SOURCES ui_core_test.c LINK xiaotai_ui_core)
xiaotai_host_test(ui_pixels SOURCES ui_pixels_test.c LINK xiaotai_ui_core)
target_include_directories(ui_pixels PRIVATE "../src")

if(_xt_have_lvgl9)
    xiaotai_host_test(ui_lvgl_step SOURCES ui_lvgl_step_test.c LINK xiaotai_ui_core)
    target_include_directories(ui_lvgl_step PRIVATE "../src")
endif()

if(XIAOTAI_HOST_SANITIZE)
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
