# SPDX-License-Identifier: MIT
xiaotai_host_test(desk_selftest SOURCES desk_selftest_test.c LINK xiaotai_desk_console xiaotai_desk xiaotai_bridge)
if(TEST desk_selftest)
    set_tests_properties(desk_selftest PROPERTIES TIMEOUT 30)
endif()
