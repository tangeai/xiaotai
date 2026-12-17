# SPDX-License-Identifier: MIT
xiaotai_host_test(desk_status SOURCES desk_status_test.c LINK xiaotai_desk)
if(TEST desk_status)
    set_tests_properties(desk_status PROPERTIES TIMEOUT 30)
endif()
