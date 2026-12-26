# SPDX-License-Identifier: MIT
# Compile the same standalone units as both M33 audits, without linking a backend.
if(XIAOTAI_HOST_SANITIZE)
    set(contract_flags -pedantic-errors -Wall -Wextra -Werror -fsyntax-only
        "-I${XIAOTAI_ROOT}/core/desk/include" "-I${XIAOTAI_ROOT}/common/framework/include"
        "-I${XIAOTAI_ROOT}/port/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../src/ui_contract_test.c"
        "${CMAKE_CURRENT_SOURCE_DIR}/../src/live_business_contract_test.c")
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

set(live_business_sources live_business_test.c view_devices.c ../../media/tests/camera_fixture.c)
set(live_business_wraps LINKER:--wrap=xiaotai_board_selected LINKER:--wrap=xiaotai_lease_request LINKER:--wrap=xiaotai_lease_confirm_return LINKER:--wrap=xiaotai_run LINKER:--wrap=xiaotai_task_create LINKER:--wrap=xiaotai_mem_has_external)
xiaotai_host_test(desk_live_business SOURCES ${live_business_sources} LINK xiaotai_desk xiaotai_hal INCLUDE ../src)
if(TEST desk_live_business)
    add_test(NAME desk_live_business_busy COMMAND desk_live_business busy)
    set_tests_properties(desk_live_business_busy PROPERTIES LABELS desk TIMEOUT 30)
endif()

# The contacts capacity case on the business built as for a board without
# external RAM (core/desk/Kconfig).
list(TRANSFORM desk_sources PREPEND "../" OUTPUT_VARIABLE desk_sources_here)
get_target_property(desk_links xiaotai_desk INTERFACE_LINK_LIBRARIES)
xiaotai_host_test(desk_live_business_small_book SOURCES ${live_business_sources} ${desk_sources_here}
    LINK ${desk_links} xiaotai_hal INCLUDE ../include ../src)
target_compile_definitions(desk_live_business_small_book PRIVATE CONFIG_XIAOTAI_DESK_CONTACTS_MAX=16)

foreach(target desk_live_business desk_live_business_small_book)
    if(TEST ${target})
        target_link_options(${target} PRIVATE ${live_business_wraps})
        set_tests_properties(${target} PROPERTIES TIMEOUT 30)
    endif()
endforeach()
