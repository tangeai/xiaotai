# SPDX-License-Identifier: MIT
# Compile the same standalone units as both M33 audits, without linking a backend.
if(XIAOTAI_HOST_SANITIZE)
    set(contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/core/desk/include" "-I${XIAOTAI_ROOT}/common/framework/include"
        "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/ui_contract_test.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../live/tests/live_business_contract_test.c")
    add_test(NAME core_ui_contract_c11 COMMAND ${CMAKE_C_COMPILER} -std=c11 ${contract_flags})
    add_test(NAME core_ui_contract_cpp17 COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${contract_flags})
    set(desk_ui_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/common/framework/include" "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/desk_ui_contract_test.c")
    add_test(NAME core_desk_ui_contract_c11 COMMAND ${CMAKE_C_COMPILER} -std=c11 ${desk_ui_flags})
    add_test(NAME core_desk_ui_contract_cpp17 COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -x c++ ${desk_ui_flags})
endif()

xiaotai_host_test(desk_status SOURCES desk_status_test.c LINK xiaotai_desk)
if(TEST desk_status)
    set_tests_properties(desk_status PROPERTIES TIMEOUT 30)
endif()

xiaotai_host_test(desk_ui SOURCES desk_ui_test.c LINK xiaotai_desk TIMEOUT 30)
