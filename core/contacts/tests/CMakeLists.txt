# SPDX-License-Identifier: MIT
xiaotai_host_test(core_contacts SOURCES contacts_test.c LINK xiaotai_contacts xiaotai_api)

xiaotai_host_test(cloud_wire_contract SOURCES cloud_wire_contract.c
    INCLUDE_ONLY xiaotai_contacts xiaotai_json xiaotai_port INCLUDE "${XIAOTAI_ROOT}/net/api/include")
set_target_properties(cloud_wire_contract PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_compile_options(cloud_wire_contract PRIVATE -pedantic-errors -Wall -Wextra -Werror)
if(XIAOTAI_HOST_SANITIZE)
    foreach(std c++17 c++20)
        add_custom_command(TARGET cloud_wire_contract PRE_LINK
            COMMAND ${CMAKE_CXX_COMPILER} -std=${std} -x c++ -pedantic-errors -Wall -Wextra -Werror
                    -fsyntax-only "-I${XIAOTAI_ROOT}/net/api/include" "-I${XIAOTAI_ROOT}/port/include"
                    "-I${XIAOTAI_ROOT}/core/contacts/include" "-I${XIAOTAI_ROOT}/common/json/include"
                    "${CMAKE_CURRENT_SOURCE_DIR}/cloud_wire_contract.c"
            VERBATIM)
    endforeach()
endif()
