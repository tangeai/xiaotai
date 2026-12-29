# SPDX-License-Identifier: MIT
# Compile the new wiring in isolation until the startup owner can switch over.
cmake_minimum_required(VERSION 3.16)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(xiaotai_assembly C)
endif()

add_library(xiaotai_assembly OBJECT live_providers.c live_surface.c lua_hw_control.c)
target_compile_features(xiaotai_assembly PRIVATE c_std_11)
get_filename_component(XIAOTAI_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
target_include_directories(xiaotai_assembly PRIVATE
    "${XIAOTAI_ROOT}/common/framework/include"
    "${XIAOTAI_ROOT}/port/include"
    "${XIAOTAI_ROOT}/net/include"
    "${XIAOTAI_ROOT}/net/api/include"
    "${XIAOTAI_ROOT}/app/status_panel/include"
    "${XIAOTAI_ROOT}/core/desk/include"
    "${XIAOTAI_ROOT}/core/media/include"
    "${XIAOTAI_ROOT}/hal/include")

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    # Supply only the host configuration required by xiaotai/config.h.
    configure_file("${XIAOTAI_ROOT}/port/host/include/xiaotai_config_port.h"
                   xiaotai_config_port.h COPYONLY)
    target_include_directories(xiaotai_assembly PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")

    enable_testing()
    add_executable(assembly_providers_test "${XIAOTAI_ROOT}/tools/tests/assembly_providers_test.c")
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(xiaotai_assembly PRIVATE -Wall -Wextra -Werror)
        target_compile_options(assembly_providers_test PRIVATE -Wall -Wextra -Werror)
    endif()
    target_link_libraries(assembly_providers_test PRIVATE xiaotai_assembly)
    target_include_directories(assembly_providers_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}" "$<TARGET_PROPERTY:xiaotai_assembly,INCLUDE_DIRECTORIES>")
    add_test(NAME assembly_providers COMMAND assembly_providers_test)
endif()
