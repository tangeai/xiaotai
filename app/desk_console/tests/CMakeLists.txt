# SPDX-License-Identifier: MIT
xiaotai_host_test(desk_selftest SOURCES desk_selftest_test.c LINK xiaotai_desk_console xiaotai_desk xiaotai_bridge)
if(TEST desk_selftest)
    set_tests_properties(desk_selftest PROPERTIES TIMEOUT 30)
endif()

xiaotai_host_test(desk_console_status SOURCES desk_console_status_test.c
                  LINK xiaotai_desk_console xiaotai_desk xiaotai_bridge)
if(TEST desk_console_status)
    set_tests_properties(desk_console_status PROPERTIES TIMEOUT 30)
endif()

# ① needs no header of ②: only the contract, the common foundation and the port.
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME app_desk_console_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${XIAOTAI_ROOT}/port/host/include" "-I${XIAOTAI_ROOT}/common/at/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../include"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/desk_console.c")
endif()

xiaotai_host_test(live_commands SOURCES live_commands_test.c ../src/live_commands.c ../assembly/live_console_app.c
                  INCLUDE_ONLY xiaotai_framework xiaotai_port xiaotai_at xiaotai_eventlog INCLUDE ../include ../src)
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME app_live_commands_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${XIAOTAI_ROOT}/port/host/include"
             "-I${XIAOTAI_ROOT}/common/at/include"
             "-I${XIAOTAI_ROOT}/common/eventlog/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../src"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../include"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/live_commands.c"
             "${CMAKE_CURRENT_SOURCE_DIR}/../assembly/live_console_app.c")
endif()

xiaotai_host_test(live_console_at SOURCES live_console_at_test.c
                  LINK xiaotai_desk_console xiaotai_at xiaotai_eventlog xiaotai_framework xiaotai_port
                  INCLUDE ../src)
target_link_options(live_console_at PRIVATE LINKER:--wrap=xiaotai_task_create)
if(TEST live_console_at)
    set_tests_properties(live_console_at PROPERTIES LABELS desk_console TIMEOUT 30)
endif()

# The desktop application through its public entry, one process per case.
xiaotai_host_test(desk_app SOURCES desk_app_test.c LINK xiaotai_desk_app xiaotai_port
                  INCLUDE_ONLY xiaotai_desk_console xiaotai_at TIMEOUT 30)
target_link_options(desk_app PRIVATE LINKER:--wrap=xiaotai_desk_console_init
                    LINKER:--wrap=xiaotai_signal_init LINKER:--wrap=xiaotai_signal_deinit)
