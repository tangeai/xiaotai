# SPDX-License-Identifier: MIT
xiaotai_host_test(lua_ui SOURCES lua_ui_test.c kit.c LINK xiaotai_lua_ui xiaotai_port pthread
                  INCLUDE "${XIAOTAI_ROOT}/product/third_party/lua" TIMEOUT 120)
target_compile_definitions(lua_ui PRIVATE LUA_UI_FUZZ_FILE="${CMAKE_CURRENT_SOURCE_DIR}/../examples/hello.lua")
# NFR-02: the component refuses a target without external RAM at configure time.
add_test(NAME lua_ui_needs_external_ram COMMAND ${CMAKE_COMMAND} -P "${CMAKE_CURRENT_SOURCE_DIR}/external_ram_gate.cmake")
set_tests_properties(lua_ui_needs_external_ram PROPERTIES LABELS lua_ui TIMEOUT 30)
# Building many nodes in one callback. The test charges a made-up time for each
# LVGL object, text and layout, so it needs a linker with --wrap.
if(NOT APPLE)
    xiaotai_host_test(lua_ui_turn SOURCES lua_ui_turn_test.c kit.c LINK xiaotai_lua_ui TIMEOUT 120)
    target_link_options(lua_ui_turn PRIVATE "LINKER:--wrap=lv_obj_create,--wrap=lv_timer_create,--wrap=lv_obj_class_create_obj,--wrap=lv_label_set_text,--wrap=lv_obj_update_layout,--wrap=lv_anim_timeline_create,--wrap=lv_image_decoder_create")
endif()

set(hw_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
    "-I${CMAKE_CURRENT_SOURCE_DIR}/../include" "-I${XIAOTAI_ROOT}/common/framework/include"
    "-I${XIAOTAI_ROOT}/port/include" -isystem "$<TARGET_PROPERTY:lvgl,SOURCE_DIR>" -DLV_CONF_SKIP
    "${CMAKE_CURRENT_SOURCE_DIR}/hw_control_contract_test.c")
add_test(NAME lua_ui_hw_contract_c11 COMMAND ${CMAKE_C_COMPILER} -std=c11 ${hw_contract_flags})
foreach(std IN ITEMS 17 20)
    add_test(NAME lua_ui_hw_contract_cpp${std}
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++${std} -x c++ ${hw_contract_flags})
endforeach()
set(defer_refresh_contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
    "-I${CMAKE_CURRENT_SOURCE_DIR}/../include" "-I${XIAOTAI_ROOT}/common/framework/include"
    "-I${XIAOTAI_ROOT}/port/include" -isystem "$<TARGET_PROPERTY:lvgl,SOURCE_DIR>" -DLV_CONF_SKIP
    "${CMAKE_CURRENT_SOURCE_DIR}/defer_refresh_contract_test.c")
add_test(NAME lua_ui_defer_refresh_contract_c11 COMMAND ${CMAKE_C_COMPILER} -std=c11 ${defer_refresh_contract_flags})
foreach(std IN ITEMS 17 20)
    add_test(NAME lua_ui_defer_refresh_contract_cpp${std}
             COMMAND ${CMAKE_CXX_COMPILER} -std=c++${std} -x c++ ${defer_refresh_contract_flags})
endforeach()
set_tests_properties(lua_ui_defer_refresh_contract_c11 lua_ui_defer_refresh_contract_cpp17
                     lua_ui_defer_refresh_contract_cpp20 PROPERTIES LABELS lua_ui TIMEOUT 30)
xiaotai_host_test(lua_ui_defer_refresh_contract SOURCES defer_refresh_contract_test.c
                  INCLUDE_ONLY xiaotai_lua_ui)
target_compile_definitions(lua_ui_defer_refresh_contract PRIVATE LV_CONF_SKIP)
xiaotai_host_test(lua_ui_defer_refresh_ui_core SOURCES defer_refresh_ui_core_test.c
                  LINK xiaotai_lua_ui xiaotai_ui_core xiaotai_framework xiaotai_port lvgl::lvgl m
                  TIMEOUT 30)
xiaotai_host_test(lua_ui_hw_control SOURCES hw_control_test.c kit.c LINK xiaotai_lua_ui)
xiaotai_host_test(lua_ui_focus SOURCES focus_test.c kit.c LINK xiaotai_lua_ui)
target_compile_definitions(lua_ui_focus PRIVATE LUA_UI_HELLO_FILE="${CMAKE_CURRENT_SOURCE_DIR}/../examples/hello.lua")
