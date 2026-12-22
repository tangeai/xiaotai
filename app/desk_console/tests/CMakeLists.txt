# SPDX-License-Identifier: MIT
xiaotai_host_test(desk_selftest SOURCES desk_selftest_test.c LINK xiaotai_desk_console xiaotai_desk xiaotai_bridge)
if(TEST desk_selftest)
    set_tests_properties(desk_selftest PROPERTIES TIMEOUT 30)
endif()

xiaotai_host_test(live_commands SOURCES live_commands_test.c ../src/live_commands.c INCLUDE_ONLY xiaotai_framework xiaotai_port INCLUDE ../src)
if(XIAOTAI_HOST_SANITIZE)
    add_test(NAME app_live_commands_headers_c11
             COMMAND ${CMAKE_C_COMPILER} -std=c11 -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
             "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
             "-I${XIAOTAI_ROOT}/port/host/include"
             "-I${CMAKE_CURRENT_SOURCE_DIR}/../src"
             "${CMAKE_CURRENT_SOURCE_DIR}/../src/live_commands.c")
endif()
