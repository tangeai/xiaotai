# SPDX-License-Identifier: MIT
xiaotai_host_test(status_panel SOURCES status_panel_test.c LINK xiaotai_status_panel)
xiaotai_host_test(touch_ui SOURCES touch_ui_test.c LINK xiaotai_status_panel)
xiaotai_host_test(key_gesture SOURCES key_gesture_test.c ../../ui_core/src/key_gesture.c
                  INCLUDE_ONLY xiaotai_framework xiaotai_port INCLUDE ../../ui_core/include)

list(TRANSFORM panel_screen_sources PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/../" OUTPUT_VARIABLE screen_units)
list(TRANSFORM panel_live_sources PREPEND "../" OUTPUT_VARIABLE live_screen_sources)
list(APPEND live_screen_sources ../../ui_core/src/key_gesture.c)
# Keep literal test names visible to the layer discovery in pre_pr_check.py.
set(live_screen_args SOURCES live_screen_test.c ${live_screen_sources}
    INCLUDE_ONLY xiaotai_framework xiaotai_port INCLUDE ../include ../src ../../ui_core/include)
xiaotai_host_test(live_screen ${live_screen_args})
xiaotai_host_test(live_screen_00 ${live_screen_args})
xiaotai_host_test(live_screen_01 ${live_screen_args})
xiaotai_host_test(live_screen_10 ${live_screen_args})
foreach(target live_screen live_screen_00 live_screen_01 live_screen_10)
    target_compile_definitions(${target} PRIVATE
        XIAOTAI_BRANDING_POLICY_HEADER="${CMAKE_CURRENT_SOURCE_DIR}/branding_fixture.h")
endforeach()
foreach(bits 00 01 10)
    string(SUBSTRING "${bits}" 0 1 wechat)
    string(SUBSTRING "${bits}" 1 1 room)
    target_compile_definitions(live_screen_${bits} PRIVATE XIAOTAI_FEATURE_WECHAT=${wechat} XIAOTAI_FEATURE_ROOM=${room})
endforeach()

# Exercise the production panel and framework lifecycle without another copy of the renderer.
xiaotai_host_test(app_live_video_display SOURCES live_video_display_test.c LINK xiaotai_status_panel INCLUDE ../src)

# Exercise both touch entries with the real button adapter and a failing panel.
set(live_key_sources live_key_under_touch_failure_test.c ${live_screen_sources} ../../../hal/adapters/button_gpio.c)
xiaotai_host_test(app_live_key_under_touch_failure SOURCES ${live_key_sources}
                  LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework
                  INCLUDE ../include ../src ../../ui_core/include ../../../hal/drivers/include)
xiaotai_host_test(app_live_key_under_touch_failure_standalone SOURCES ${live_key_sources}
                  LINK xiaotai_hal INCLUDE_ONLY xiaotai_framework
                  INCLUDE ../include ../src ../../ui_core/include ../../../hal/drivers/include)
target_compile_definitions(app_live_key_under_touch_failure PRIVATE XIAOTAI_BUTTON_GPIO_TEST=1 STANDALONE_TOUCH=0)
target_compile_definitions(app_live_key_under_touch_failure_standalone PRIVATE XIAOTAI_BUTTON_GPIO_TEST=1 STANDALONE_TOUCH=1)
if(XIAOTAI_HOST_SANITIZE)
    # Check the full include tree so a forwarding header cannot restore the old assembly dependency.
    add_test(NAME app_key_gesture_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only -H
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${XIAOTAI_ROOT}/port/host/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../../ui_core/include"
             "${CMAKE_CURRENT_SOURCE_DIR}/../../ui_core/src/key_gesture.c")
    set_tests_properties(app_key_gesture_headers_c11 PROPERTIES FAIL_REGULAR_EXPRESSION "/xiaotai/[^/ ]+_assembly[.]h")
    add_test(NAME app_live_screen_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${XIAOTAI_ROOT}/port/host/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../include" "-I${CMAKE_CURRENT_SOURCE_DIR}/../src"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../../ui_core/include"
             ${screen_units})
endif()

# ① needs no header of ②: only the contract, the common foundation and the port.
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME app_status_panel_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../include" "-I${CMAKE_CURRENT_SOURCE_DIR}/../src"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/status_panel.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/touch_ui.c")
    set_tests_properties(app_key_gesture_headers_c11 app_live_screen_headers_c11 app_status_panel_headers_c11
                         PROPERTIES LABELS status_panel)
endif()

xiaotai_host_test(live_assembly_smoke SOURCES live_assembly_smoke_test.c
                  LINK xiaotai_live_start xiaotai_status_panel xiaotai_desk_console xiaotai_net xiaotai_at xiaotai_eventlog
                  INCLUDE ../src ../../desk_console/src ../../../core/live/src)
if(APPLE)
    # Keep the host C linker wrapper when optional graphics libraries use C++.
    set_property(TARGET live_assembly_smoke PROPERTY LINKER_LANGUAGE C)
endif()
target_link_options(live_assembly_smoke PRIVATE
    LINKER:--wrap=xiaotai_hal_live_prepare
    LINKER:--wrap=xiaotai_hal_network_count
    LINKER:--wrap=xiaotai_hal_network
    LINKER:--wrap=xiaotai_console_open)
if(TEST live_assembly_smoke)
    set_tests_properties(live_assembly_smoke PROPERTIES LABELS status_panel TIMEOUT 30)
endif()

# Keys through the real business: hanging up an answered call before it talks.
xiaotai_host_test(app_live_call_hangup SOURCES live_call_hangup_test.c LINK xiaotai_status_panel xiaotai_desk
                  INCLUDE ../src ../../../core/live/src)
# The standby CALL replay needs the product bindings in the classifier itself.
target_sources(app_live_call_hangup PRIVATE ../../ui_core/src/key_gesture.c)
ui_key_policy(app_live_call_hangup "${XIAOTAI_ROOT}/firmware/linux/xiaotai-linux-sample/generated")
if(TEST app_live_call_hangup)
    set_tests_properties(app_live_call_hangup PROPERTIES TIMEOUT 60)
    # A hasty double press on 挂断, 拒接 or 结束: keys and a talk with 小钛, each long enough for its own run.
    add_test(NAME app_live_call_hangup_twice_key COMMAND app_live_call_hangup key)
    add_test(NAME app_live_call_hangup_twice_ai COMMAND app_live_call_hangup ai)
    set_tests_properties(app_live_call_hangup_twice_key
                         app_live_call_hangup_twice_ai PROPERTIES LABELS status_panel TIMEOUT 60)
endif()

# Existing full-product replays assert call labels, key actions and session state.
# Keep them intact even in a reduced build. The configured test below uses the product flags.
set(replay_features "")
set(reduced_product OFF)
foreach(feature IN LISTS ui_feature_names)
    list(APPEND replay_features XIAOTAI_FEATURE_${feature}=1)
    if(NOT "${XIAOTAI_FEATURE_${feature}}")
        set(reduced_product ON)
    endif()
endforeach()
if(reduced_product)
    # These replays normally use the library's live screen, which may omit call / AI keys.
    foreach(target app_live_call_hangup live_assembly_smoke app_live_video_display)
        target_sources(${target} PRIVATE ${screen_units})
    endforeach()
endif()
foreach(target live_screen app_live_key_under_touch_failure app_live_key_under_touch_failure_standalone
               app_live_call_hangup live_assembly_smoke app_live_video_display)
    target_compile_definitions(${target} PRIVATE ${replay_features})
endforeach()
foreach(target status_panel touch_ui key_gesture)
    target_compile_definitions(${target} PRIVATE ${ui_features})
endforeach()

set(feature_sources live_features_test.c ${live_screen_sources})
xiaotai_host_test(live_features_111111 SOURCES ${feature_sources}
    INCLUDE ../include ../src ../../ui_core/include LINK xiaotai_framework xiaotai_port)
xiaotai_host_test(live_features_001000 SOURCES ${feature_sources}
    INCLUDE ../include ../src ../../ui_core/include LINK xiaotai_framework xiaotai_port)
xiaotai_host_test(live_features_111100 SOURCES ${feature_sources}
    INCLUDE ../include ../src ../../ui_core/include LINK xiaotai_framework xiaotai_port)
xiaotai_host_test(live_features_100010 SOURCES ${feature_sources}
    INCLUDE ../include ../src ../../ui_core/include LINK xiaotai_framework xiaotai_port)
xiaotai_host_test(live_features_configured SOURCES ${feature_sources}
    INCLUDE ../include ../src ../../ui_core/include LINK xiaotai_framework xiaotai_port)
target_compile_definitions(live_features_configured PRIVATE ${ui_features})
foreach(bits 111111 001000 111100 100010)
    set(index 0)
    foreach(feature IN LISTS ui_feature_names)
        string(SUBSTRING "${bits}" ${index} 1 value)
        target_compile_definitions(live_features_${bits} PRIVATE XIAOTAI_FEATURE_${feature}=${value})
        math(EXPR index "${index}+1")
    endforeach()
endforeach()
foreach(bits configured 111111 001000 111100 100010)
    target_compile_definitions(live_features_${bits} PRIVATE
        xiaotai_ui_snapshot=fixture_snapshot xiaotai_ui_post=fixture_post)
    set_property(TARGET live_features_${bits} PROPERTY C_EXTENSIONS OFF)
endforeach()
