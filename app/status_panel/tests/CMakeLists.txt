# SPDX-License-Identifier: MIT
xiaotai_host_test(status_panel SOURCES status_panel_test.c LINK xiaotai_status_panel)
xiaotai_host_test(touch_ui SOURCES touch_ui_test.c LINK xiaotai_status_panel)
xiaotai_host_test(key_gesture SOURCES key_gesture_test.c ../../ui_core/src/key_gesture.c
                  INCLUDE_ONLY xiaotai_framework xiaotai_port INCLUDE ../../ui_core/include)

list(TRANSFORM panel_live_sources PREPEND "../" OUTPUT_VARIABLE live_screen_sources)
list(APPEND live_screen_sources ota_snapshot_stub.c ../../ui_core/src/key_gesture.c)
xiaotai_host_test(live_screen SOURCES live_screen_test.c ${live_screen_sources} INCLUDE_ONLY xiaotai_framework xiaotai_port INCLUDE ../include ../src ../../ui_core/include)
target_compile_definitions(live_screen PRIVATE XIAOTAI_STATUS_PANEL_CJK=${panel_cjk})
# The same behavior on an upright panel: 368x448, as on the ESP32-C6 AMOLED board.
xiaotai_host_test(live_screen_portrait SOURCES live_screen_test.c ${live_screen_sources} INCLUDE_ONLY xiaotai_framework xiaotai_port INCLUDE ../include ../src ../../ui_core/include)
target_compile_definitions(live_screen_portrait PRIVATE XIAOTAI_STATUS_PANEL_CJK=${panel_cjk} TEST_PORTRAIT=1)
set(ota_ascii_sources ${live_screen_sources})
list(REMOVE_ITEM ota_ascii_sources ../src/status_panel_cjk16.c)
xiaotai_host_test(live_screen_ota_ascii SOURCES live_screen_test.c ${ota_ascii_sources} INCLUDE_ONLY xiaotai_framework xiaotai_port
                  INCLUDE ../include ../src ../../ui_core/include)
target_compile_definitions(live_screen_ota_ascii PRIVATE XIAOTAI_STATUS_PANEL_CJK=0 TEST_OTA_ASCII=1)
xiaotai_host_test(live_screen_ota_small SOURCES live_screen_test.c ${live_screen_sources} INCLUDE_ONLY xiaotai_framework xiaotai_port
                  INCLUDE ../include ../src ../../ui_core/include)
target_compile_definitions(live_screen_ota_small PRIVATE XIAOTAI_STATUS_PANEL_CJK=${panel_cjk} TEST_OTA_SMALL=1)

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
target_compile_definitions(app_live_key_under_touch_failure PRIVATE XIAOTAI_STATUS_PANEL_CJK=${panel_cjk}
                           XIAOTAI_BUTTON_GPIO_TEST=1 STANDALONE_TOUCH=0)
target_compile_definitions(app_live_key_under_touch_failure_standalone PRIVATE XIAOTAI_STATUS_PANEL_CJK=${panel_cjk}
                           XIAOTAI_BUTTON_GPIO_TEST=1 STANDALONE_TOUCH=1)
if(XIAOTAI_HOST_SANITIZE)
    # Check the full include tree so a forwarding header cannot restore the old assembly dependency.
    add_test(NAME app_key_gesture_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only -H
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${XIAOTAI_ROOT}/port/host/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../../ui_core/include"
             "${CMAKE_CURRENT_SOURCE_DIR}/../../ui_core/src/key_gesture.c")
    set_tests_properties(app_key_gesture_headers_c11 PROPERTIES FAIL_REGULAR_EXPRESSION "/live_assembly[.]h")
    add_test(NAME app_live_screen_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${XIAOTAI_ROOT}/port/host/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../include" "-I${CMAKE_CURRENT_SOURCE_DIR}/../src"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../../ui_core/include"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/live_screen.c")
endif()

# ① needs no header of ②: only the contract, the common foundation and the port.
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME app_status_panel_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../include" "-I${CMAKE_CURRENT_SOURCE_DIR}/../src"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/status_panel.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/touch_ui.c")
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

# Touch and keys through the real business: hanging up an answered call before it talks.
xiaotai_host_test(app_live_call_hangup SOURCES live_call_hangup_test.c LINK xiaotai_status_panel xiaotai_desk
                  INCLUDE ../src ../../../core/live/src)
if(TEST app_live_call_hangup)
    set_tests_properties(app_live_call_hangup PROPERTIES TIMEOUT 60)
    # A hasty double press on 挂断, 拒接 or 结束: touch, keys and a talk with 小钛, each long enough for its own run.
    add_test(NAME app_live_call_hangup_twice_touch COMMAND app_live_call_hangup touch)
    add_test(NAME app_live_call_hangup_twice_key COMMAND app_live_call_hangup key)
    add_test(NAME app_live_call_hangup_twice_ai COMMAND app_live_call_hangup ai)
    set_tests_properties(app_live_call_hangup_twice_touch app_live_call_hangup_twice_key
                         app_live_call_hangup_twice_ai PROPERTIES TIMEOUT 60)
endif()
